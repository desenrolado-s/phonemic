package com.phonemic.app;

import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.media.audiofx.AcousticEchoCanceler;
import android.media.audiofx.NoiseSuppressor;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

public class AudioStreamer implements Runnable {
    public static final int SAMPLE_RATE = 48000;
    public static final int FRAME_SAMPLES = 480; /* 10 ms */
    public static final int FRAME_BYTES = FRAME_SAMPLES * 2;

    public interface Listener {
        void onStateChanged(boolean connected, String status, String error);
        void onTelemetry(int levelPct, int rttMs);
    }

    private final String host;
    private final int port;
    private final boolean useTcp;
    private final boolean useDsp;
    private final Listener listener;

    private volatile boolean running = true;
    private volatile boolean muted = false;
    private volatile float gain = 1.0f;
    private volatile int lastRttMs = -1;

    private Thread thread;

    public AudioStreamer(String host, int port, boolean useTcp, boolean useDsp, Listener listener) {
        this.host = host;
        this.port = port;
        this.useTcp = useTcp;
        this.useDsp = useDsp;
        this.listener = listener;
    }

    public void start() {
        thread = new Thread(this, "PhoneMicStreamer");
        thread.start();
    }

    public void stop() {
        running = false;
        if (thread != null) {
            thread.interrupt();
            try {
                thread.join(800);
            } catch (InterruptedException ignored) {}
        }
    }

    public void setMuted(boolean muted) {
        this.muted = muted;
    }

    public boolean isMuted() {
        return muted;
    }

    public void setGain(float gain) {
        this.gain = Math.max(0.0f, Math.min(2.5f, gain));
    }

    private AudioRecord createAudioRecord() {
        int minBuf = AudioRecord.getMinBufferSize(
                SAMPLE_RATE,
                AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT);
        int bufSize = Math.max(minBuf, FRAME_BYTES * 8);

        int[] sources = new int[] {
                MediaRecorder.AudioSource.VOICE_COMMUNICATION,
                MediaRecorder.AudioSource.MIC
        };
        for (int src : sources) {
            try {
                AudioRecord rec = new AudioRecord(
                        src,
                        SAMPLE_RATE,
                        AudioFormat.CHANNEL_IN_MONO,
                        AudioFormat.ENCODING_PCM_16BIT,
                        bufSize);
                if (rec.getState() == AudioRecord.STATE_INITIALIZED) {
                    return rec;
                }
                rec.release();
            } catch (SecurityException se) {
                throw se;
            } catch (Exception ignored) {}
        }
        return null;
    }

    @Override
    public void run() {
        AudioRecord recorder = null;
        NoiseSuppressor ns = null;
        AcousticEchoCanceler aec = null;
        DatagramSocket udpSock = null;
        Socket tcpSock = null;

        try {
            recorder = createAudioRecord();
            if (recorder == null) {
                listener.onStateChanged(false, "Erro", "Não foi possível abrir o microfone");
                return;
            }

            if (useDsp) {
                int sessionId = recorder.getAudioSessionId();
                if (NoiseSuppressor.isAvailable()) {
                    ns = NoiseSuppressor.create(sessionId);
                    if (ns != null) ns.setEnabled(true);
                }
                if (AcousticEchoCanceler.isAvailable()) {
                    aec = AcousticEchoCanceler.create(sessionId);
                    if (aec != null) aec.setEnabled(true);
                }
            }

            InetAddress addr = InetAddress.getByName(host);
            OutputStream tcpOut = null;

            if (useTcp) {
                tcpSock = new Socket();
                tcpSock.connect(new InetSocketAddress(addr, port), 4000);
                tcpSock.setTcpNoDelay(true);
                tcpOut = tcpSock.getOutputStream();
                final InputStream tcpIn = tcpSock.getInputStream();
                Thread pongReader = new Thread(() -> readTcpPongs(tcpIn), "PhoneMicTcpPong");
                pongReader.setDaemon(true);
                pongReader.start();
            } else {
                udpSock = new DatagramSocket();
                final DatagramSocket sRef = udpSock;
                Thread pongReader = new Thread(() -> readUdpPongs(sRef), "PhoneMicUdpPong");
                pongReader.setDaemon(true);
                pongReader.start();
            }

            recorder.startRecording();
            listener.onStateChanged(true, useTcp ? "Transmitindo (TCP)" : "Transmitindo (UDP)", null);

            short[] samples = new short[FRAME_SAMPLES];
            byte[] packet = new byte[(useTcp ? 8 : 12) + FRAME_BYTES];
            byte[] pingPkt = new byte[useTcp ? 8 : 12];
            int seq = 0;
            long lastPingNs = 0;
            int uiCounter = 0;

            while (running) {
                int read = recorder.read(samples, 0, FRAME_SAMPLES, AudioRecord.READ_BLOCKING);
                if (read <= 0) continue;

                float g = gain;
                boolean m = muted;
                double sumSq = 0.0;
                int hdrLen = useTcp ? 8 : 12;

                for (int i = 0; i < read; i++) {
                    int val;
                    if (m) {
                        val = 0;
                    } else {
                        float f = samples[i] * g;
                        if (f > 32767.0f) f = 32767.0f;
                        if (f < -32768.0f) f = -32768.0f;
                        val = (int) f;
                        double norm = val / 32768.0;
                        sumSq += norm * norm;
                    }
                    packet[hdrLen + i * 2] = (byte) (val & 0xFF);
                    packet[hdrLen + i * 2 + 1] = (byte) ((val >> 8) & 0xFF);
                }

                int pcmBytes = read * 2;
                seq = (seq + 1) & 0xFFFF;

                if (useTcp) {
                    int bodyLen = 4 + pcmBytes;
                    packet[0] = (byte) ((bodyLen >> 24) & 0xFF);
                    packet[1] = (byte) ((bodyLen >> 16) & 0xFF);
                    packet[2] = (byte) ((bodyLen >> 8) & 0xFF);
                    packet[3] = (byte) (bodyLen & 0xFF);
                    packet[4] = 1; /* PCM */
                    packet[5] = 0;
                    packet[6] = (byte) ((seq >> 8) & 0xFF);
                    packet[7] = (byte) (seq & 0xFF);
                    tcpOut.write(packet, 0, 8 + pcmBytes);
                } else {
                    int tsMs = (int) (System.nanoTime() / 1_000_000L);
                    packet[0] = 'P';
                    packet[1] = 'M';
                    packet[2] = 'I';
                    packet[3] = 'C';
                    packet[4] = 1; /* version */
                    packet[5] = 1; /* PCM */
                    packet[6] = (byte) ((seq >> 8) & 0xFF);
                    packet[7] = (byte) (seq & 0xFF);
                    packet[8] = (byte) ((tsMs >> 24) & 0xFF);
                    packet[9] = (byte) ((tsMs >> 16) & 0xFF);
                    packet[10] = (byte) ((tsMs >> 8) & 0xFF);
                    packet[11] = (byte) (tsMs & 0xFF);
                    udpSock.send(new DatagramPacket(packet, 12 + pcmBytes, addr, port));
                }

                long nowNs = System.nanoTime();
                if (nowNs - lastPingNs >= 1_500_000_000L) {
                    lastPingNs = nowNs;
                    int tsMs = (int) (nowNs / 1_000_000L);
                    if (useTcp) {
                        pingPkt[0] = 0; pingPkt[1] = 0; pingPkt[2] = 0; pingPkt[3] = 4;
                        pingPkt[4] = 2; pingPkt[5] = 0;
                        pingPkt[6] = (byte) ((tsMs >> 8) & 0xFF);
                        pingPkt[7] = (byte) (tsMs & 0xFF);
                        tcpOut.write(pingPkt, 0, 8);
                        lastPingSentMs = tsMs & 0xFFFF;
                    } else {
                        pingPkt[0] = 'P'; pingPkt[1] = 'M'; pingPkt[2] = 'I'; pingPkt[3] = 'C';
                        pingPkt[4] = 1; pingPkt[5] = 2;
                        pingPkt[6] = (byte) ((seq >> 8) & 0xFF);
                        pingPkt[7] = (byte) (seq & 0xFF);
                        pingPkt[8] = (byte) ((tsMs >> 24) & 0xFF);
                        pingPkt[9] = (byte) ((tsMs >> 16) & 0xFF);
                        pingPkt[10] = (byte) ((tsMs >> 8) & 0xFF);
                        pingPkt[11] = (byte) (tsMs & 0xFF);
                        udpSock.send(new DatagramPacket(pingPkt, 12, addr, port));
                    }
                }

                uiCounter++;
                if (uiCounter >= 3) {
                    uiCounter = 0;
                    double rms = m ? 0.0 : Math.sqrt(sumSq / read);
                    int pct = (int) Math.min(100, Math.round(Math.pow(rms, 0.55) * 100.0));
                    listener.onTelemetry(pct, lastRttMs);
                }
            }

            /* Send BYE */
            try {
                if (useTcp && tcpOut != null) {
                    byte[] bye = new byte[] {0, 0, 0, 4, 3, 0, 0, 0};
                    tcpOut.write(bye);
                    tcpOut.flush();
                } else if (udpSock != null) {
                    byte[] bye = new byte[] {'P', 'M', 'I', 'C', 1, 3, 0, 0, 0, 0, 0, 0};
                    udpSock.send(new DatagramPacket(bye, bye.length, addr, port));
                }
            } catch (Exception ignored) {}

            listener.onStateChanged(false, "Desconectado", null);
        } catch (Exception e) {
            if (running) {
                listener.onStateChanged(false, "Erro", e.getMessage());
            } else {
                listener.onStateChanged(false, "Desconectado", null);
            }
        } finally {
            if (ns != null) try { ns.release(); } catch (Exception ignored) {}
            if (aec != null) try { aec.release(); } catch (Exception ignored) {}
            if (recorder != null) {
                try { recorder.stop(); } catch (Exception ignored) {}
                recorder.release();
            }
            if (udpSock != null) udpSock.close();
            if (tcpSock != null) try { tcpSock.close(); } catch (IOException ignored) {}
        }
    }

    private volatile int lastPingSentMs = 0;

    private void readUdpPongs(DatagramSocket sock) {
        byte[] buf = new byte[64];
        DatagramPacket pkt = new DatagramPacket(buf, buf.length);
        while (running && !sock.isClosed()) {
            try {
                sock.receive(pkt);
                if (pkt.getLength() >= 12 &&
                    buf[0] == 'P' && buf[1] == 'M' && buf[2] == 'I' && buf[3] == 'C' &&
                    buf[5] == 4) {
                    int sentTs = ((buf[8] & 0xFF) << 24) |
                                 ((buf[9] & 0xFF) << 16) |
                                 ((buf[10] & 0xFF) << 8) |
                                 (buf[11] & 0xFF);
                    int nowMs = (int) (System.nanoTime() / 1_000_000L);
                    int rtt = nowMs - sentTs;
                    if (rtt >= 0 && rtt < 5000) lastRttMs = rtt;
                }
            } catch (Exception e) {
                break;
            }
        }
    }

    private void readTcpPongs(InputStream in) {
        byte[] buf = new byte[8];
        while (running) {
            try {
                int n = 0;
                while (n < 8) {
                    int r = in.read(buf, n, 8 - n);
                    if (r < 0) return;
                    n += r;
                }
                if (buf[4] == 4) {
                    int nowMs = ((int) (System.nanoTime() / 1_000_000L)) & 0xFFFF;
                    int rtt = (nowMs - lastPingSentMs) & 0xFFFF;
                    if (rtt >= 0 && rtt < 5000) lastRttMs = rtt;
                }
            } catch (Exception e) {
                break;
            }
        }
    }
}
