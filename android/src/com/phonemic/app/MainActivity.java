package com.phonemic.app;

import android.Manifest;
import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.ProgressBar;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.ToggleButton;

import java.util.ArrayList;
import java.util.List;

public class MainActivity extends Activity implements MicService.UiObserver {
    private static final int REQ_PERMS = 1001;
    private static final String PREFS = "phonemic_prefs";

    private EditText hostInput;
    private EditText portInput;
    private ToggleButton protoToggle;
    private Button usbPresetBtn;
    private Button connectBtn;
    private Button muteBtn;
    private ProgressBar levelMeter;
    private SeekBar gainSeek;
    private TextView gainLabel;
    private TextView rttLabel;
    private TextView statusBadge;
    private TextView infoText;
    private CheckBox nsCheck;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        hostInput = findViewById(R.id.hostInput);
        portInput = findViewById(R.id.portInput);
        protoToggle = findViewById(R.id.protoToggle);
        usbPresetBtn = findViewById(R.id.usbPresetBtn);
        connectBtn = findViewById(R.id.connectBtn);
        muteBtn = findViewById(R.id.muteBtn);
        levelMeter = findViewById(R.id.levelMeter);
        gainSeek = findViewById(R.id.gainSeek);
        gainLabel = findViewById(R.id.gainLabel);
        rttLabel = findViewById(R.id.rttLabel);
        statusBadge = findViewById(R.id.statusBadge);
        infoText = findViewById(R.id.infoText);
        nsCheck = findViewById(R.id.nsCheck);

        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        hostInput.setText(prefs.getString("host", "192.168.1.10"));
        portInput.setText(prefs.getString("port", "5555"));
        protoToggle.setChecked(prefs.getBoolean("tcp", false));
        nsCheck.setChecked(prefs.getBoolean("dsp", true));
        int savedGain = prefs.getInt("gain", 100);
        gainSeek.setProgress(savedGain);
        gainLabel.setText(savedGain + "%");
        MicService.setGain(savedGain / 100.0f);

        usbPresetBtn.setOnClickListener(v -> {
            hostInput.setText("127.0.0.1");
            portInput.setText("5555");
            protoToggle.setChecked(true); /* TCP works smoothly over adb reverse */
        });

        gainSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                gainLabel.setText(progress + "%");
                MicService.setGain(progress / 100.0f);
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt("gain", progress).apply();
            }

            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override public void onStopTrackingTouch(SeekBar seekBar) {}
        });

        connectBtn.setOnClickListener(v -> {
            if (MicService.isActive()) {
                Intent stop = new Intent(this, MicService.class);
                stop.setAction(MicService.ACTION_STOP);
                startService(stop);
            } else {
                ensurePermissionsAndStart();
            }
        });

        muteBtn.setOnClickListener(v -> {
            boolean next = !MicService.isMuted();
            MicService.setMuted(next);
            updateMuteButton(next);
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        MicService.setObserver(this);
    }

    @Override
    protected void onPause() {
        MicService.setObserver(null);
        super.onPause();
    }

    private void ensurePermissionsAndStart() {
        List<String> missing = new ArrayList<>();
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.RECORD_AUDIO);
        }
        if (Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            missing.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!missing.isEmpty()) {
            requestPermissions(missing.toArray(new String[0]), REQ_PERMS);
            return;
        }
        startMicService();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_PERMS) {
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
                startMicService();
            } else {
                infoText.setText("Permissão de microfone negada.");
            }
        }
    }

    private void startMicService() {
        String host = hostInput.getText().toString().trim();
        if (host.isEmpty()) host = "127.0.0.1";
        int port = 5555;
        try {
            port = Integer.parseInt(portInput.getText().toString().trim());
        } catch (NumberFormatException ignored) {}

        boolean tcp = protoToggle.isChecked();
        boolean dsp = nsCheck.isChecked();

        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                .putString("host", host)
                .putString("port", String.valueOf(port))
                .putBoolean("tcp", tcp)
                .putBoolean("dsp", dsp)
                .apply();

        Intent i = new Intent(this, MicService.class);
        i.setAction(MicService.ACTION_START);
        i.putExtra(MicService.EXTRA_HOST, host);
        i.putExtra(MicService.EXTRA_PORT, port);
        i.putExtra(MicService.EXTRA_TCP, tcp);
        i.putExtra(MicService.EXTRA_DSP, dsp);

        if (Build.VERSION.SDK_INT >= 26) {
            startForegroundService(i);
        } else {
            startService(i);
        }
    }

    private void updateMuteButton(boolean muted) {
        muteBtn.setText(muted ? "Mutado (Toque para Ativar)" : "Mutar");
        muteBtn.setBackgroundColor(muted ? Color.parseColor("#7F1D1D") : Color.parseColor("#222733"));
    }

    @Override
    public void onServiceState(boolean active, String status, String error) {
        runOnUiThread(() -> {
            statusBadge.setText(status);
            if (error != null && !error.isEmpty()) {
                statusBadge.setBackgroundColor(Color.parseColor("#7F1D1D"));
                statusBadge.setTextColor(Color.parseColor("#FCA5A5"));
                infoText.setText("Erro: " + error);
            } else if (active) {
                statusBadge.setBackgroundColor(Color.parseColor("#14532D"));
                statusBadge.setTextColor(Color.parseColor("#4ADE80"));
                infoText.setText("Transmitindo em segundo plano. Pode desligar a tela.");
            } else {
                statusBadge.setBackgroundColor(Color.parseColor("#252A35"));
                statusBadge.setTextColor(Color.parseColor("#9BA3B4"));
                levelMeter.setProgress(0);
                rttLabel.setText("-- ms");
                infoText.setText("Funciona em segundo plano com a tela desligada (Foreground Service).");
            }

            connectBtn.setText(active ? "Desconectar" : "Conectar Microfone");
            connectBtn.setBackgroundColor(active ? Color.parseColor("#DC2626") : Color.parseColor("#2563EB"));
            muteBtn.setEnabled(active);
            updateMuteButton(MicService.isMuted());
            hostInput.setEnabled(!active);
            portInput.setEnabled(!active);
            protoToggle.setEnabled(!active);
            usbPresetBtn.setEnabled(!active);
            nsCheck.setEnabled(!active);
        });
    }

    @Override
    public void onServiceTelemetry(int levelPct, int rttMs) {
        runOnUiThread(() -> {
            levelMeter.setProgress(levelPct);
            rttLabel.setText(rttMs >= 0 ? (rttMs + " ms") : "-- ms");
        });
    }
}
