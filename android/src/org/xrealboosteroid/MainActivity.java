package org.xrealboosteroid;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Lightweight phone companion for native xreal-boosteroid on XREAL One Pro:
 * - 1-tap login on the phone (browser QR-link or Email/Password)
 * - Game library & search + basic stream settings (1080p/720p, 60/30 fps, Opus audio, bitrate)
 * - Serves auth tokens & selected game to the glasses over TCP :27196 (xbulk tunnel)
 * - Forwards Bluetooth/USB gamepad input to the glasses over UDP :27195 (XPAD)
 * - Zero video processing on the phone (minimal battery draw)
 */
public final class MainActivity extends Activity {
    private static final String PREFS = "xreal_boosteroid";
    private static final int SURFACE = 0xff20253a, TEXT = 0xfff5f5ff, MUTED = 0xffb9c0d9, ACCENT = 0xffc4ffdf;
    private static final int[] BITRATES = {0, 15, 25, 40};

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final BoosteroidCloud cloud = new BoosteroidCloud();
    private GlassesBridge bridge;
    private List<BoosteroidCloud.Game> games = new ArrayList<>();

    private int selectedAppId;
    private String selectedTitle = "";
    private boolean screenDimmed;

    // Gamepad state
    private int buttonsMask;
    private int lx, ly, rx, ry, l2 = -32767, r2 = -32767, hat;
    private boolean dpadUp, dpadRight, dpadDown, dpadLeft;
    private float hatX, hatY;

    private TextView accountTv, bridgeTv, selectedTv, libraryTv;
    private Button qrBtn, passBtn, logoutBtn, resBtn, fpsBtn, audioBtn, bitrateBtn, dimBtn, guideBtn;
    private EditText searchEt;
    private LinearLayout gamesBox;

    private final Runnable ticker = new Runnable() {
        @Override public void run() {
            refreshBridgeStatus();
            ui.postDelayed(this, 800);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().setStatusBarColor(0xff111420);
        getWindow().setNavigationBarColor(0xff111420);
        loadPrefs();
        buildUi();
        startBridge();
        refreshUi();
        if (cloud.isLoggedIn()) loadGamesAsync(null);
    }

    @Override
    protected void onStart() {
        super.onStart();
        ui.post(ticker);
    }

    @Override
    protected void onStop() {
        ui.removeCallbacks(ticker);
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        if (bridge != null) bridge.close();
        super.onDestroy();
    }

    private SharedPreferences prefs() { return getSharedPreferences(PREFS, MODE_PRIVATE); }

    private void loadPrefs() {
        SharedPreferences p = prefs();
        cloud.session.accessToken = p.getString("access_token", "");
        cloud.session.refreshToken = p.getString("refresh_token", "");
        cloud.session.userData = p.getString("user_data", "");
        String dev = p.getString("device_id", "");
        if (!dev.isEmpty()) cloud.session.deviceId = dev;
        else p.edit().putString("device_id", cloud.session.deviceId).apply();
        cloud.session.userId = p.getString("user_id", "");
        cloud.session.email = p.getString("email", "");
        cloud.session.nickname = p.getString("nickname", "");
        selectedAppId = p.getInt("selected_app_id", 0);
        selectedTitle = p.getString("selected_title", "");
    }

    private void saveSession() {
        prefs().edit()
                .putString("access_token", cloud.session.accessToken)
                .putString("refresh_token", cloud.session.refreshToken)
                .putString("user_data", cloud.session.userData)
                .putString("device_id", cloud.session.deviceId)
                .putString("user_id", cloud.session.userId)
                .putString("email", cloud.session.email)
                .putString("nickname", cloud.session.nickname)
                .apply();
    }

    private void startBridge() {
        bridge = new GlassesBridge(isLaunch -> {
            SharedPreferences p = prefs();
            boolean fullHd = p.getBoolean("res_1080", true);
            boolean fps60 = p.getBoolean("fps_60", true);
            boolean audioOn = p.getBoolean("audio_on", true);
            int bitrateKbps = p.getInt("bitrate_mbps", 0) * 1000;
            return Json.stringify(Json.obj(
                    "access_token", cloud.session.accessToken,
                    "refresh_token", cloud.session.refreshToken,
                    "user_data", cloud.session.userData,
                    "device_id", cloud.session.deviceId,
                    "user_id", cloud.session.userId,
                    "email", cloud.session.email,
                    "app_id", selectedAppId,
                    "width", fullHd ? 1920 : 1280,
                    "height", fullHd ? 1080 : 720,
                    "fps", fps60 ? 60 : 30,
                    "bitrate", bitrateKbps,
                    "audio", audioOn ? 1 : 0));
        });
        try {
            bridge.start();
        } catch (IOException e) {
            Toast.makeText(this, "Не удалось открыть порт моста: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    // ---- UI ----

    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private GradientDrawable bg(int color, int r) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(color);
        d.setCornerRadius(dp(r));
        return d;
    }

    private TextView tv(String s, int sp, int c, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(c);
        if (bold) t.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        return t;
    }

    private Button btn(String s, int bgColor, int fgColor) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTextColor(fgColor);
        b.setBackground(bg(bgColor, 14));
        b.setMinHeight(dp(46));
        return b;
    }

    private LinearLayout card() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setPadding(dp(18), dp(16), dp(18), dp(16));
        c.setBackground(bg(SURFACE, 20));
        return c;
    }

    private void add(LinearLayout parent, View child, int topDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, -2);
        lp.topMargin = dp(topDp);
        parent.addView(child, lp);
    }

    private void buildUi() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackground(new GradientDrawable(GradientDrawable.Orientation.TL_BR,
                new int[]{0xff111420, 0xff1d2541}));
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(20), dp(26), dp(20), dp(28));
        scroll.addView(root);
        setContentView(scroll);

        add(root, tv("XREAL Boosteroid", 28, TEXT, true), 0);
        add(root, tv("Вход и геймпад на телефоне · видео 1080p60 на очках", 13, MUTED, false), 4);

        // Status / Gamepad bridge card
        LinearLayout statusCard = card();
        add(root, statusCard, 16);
        add(statusCard, tv("Связь с очками (xbulk)", 14, MUTED, true), 0);
        selectedTv = tv("Игра не выбрана", 16, ACCENT, true);
        add(statusCard, selectedTv, 6);
        bridgeTv = tv("Откройте «Boosteroid» в лаунчере очков", 13, TEXT, false);
        add(statusCard, bridgeTv, 4);

        dimBtn = btn("Приглушить экран (режим геймпада)", 0xff313a56, TEXT);
        dimBtn.setOnClickListener(v -> toggleDim());
        add(statusCard, dimBtn, 10);

        guideBtn = btn("Кнопка Guide / Xbox", 0xff313a56, TEXT);
        guideBtn.setOnClickListener(v -> pulseGuide());
        add(statusCard, guideBtn, 8);

        // Auth card
        LinearLayout authCard = card();
        add(root, authCard, 16);
        add(authCard, tv("Аккаунт Boosteroid", 14, MUTED, true), 0);
        accountTv = tv("Не выполнен вход", 15, TEXT, false);
        add(authCard, accountTv, 6);

        qrBtn = btn("Войти через браузер (1 клик)", 0xff2b5c49, ACCENT);
        qrBtn.setOnClickListener(v -> startBrowserLogin());
        add(authCard, qrBtn, 10);

        passBtn = btn("Войти по Email и паролю", 0xff313a56, TEXT);
        passBtn.setOnClickListener(v -> showPasswordLogin());
        add(authCard, passBtn, 8);

        logoutBtn = btn("Выйти", 0xff313a56, MUTED);
        logoutBtn.setOnClickListener(v -> {
            cloud.session.accessToken = "";
            cloud.session.refreshToken = "";
            cloud.session.userData = "";
            cloud.session.userId = "";
            cloud.session.email = "";
            cloud.session.nickname = "";
            saveSession();
            games.clear();
            refreshUi();
            renderGames();
        });
        add(authCard, logoutBtn, 8);

        // Settings card
        LinearLayout cfgCard = card();
        add(root, cfgCard, 16);
        add(cfgCard, tv("Настройки стрима (на очках)", 14, MUTED, true), 0);

        resBtn = btn("", 0xff313a56, TEXT);
        resBtn.setOnClickListener(v -> {
            prefs().edit().putBoolean("res_1080", !prefs().getBoolean("res_1080", true)).apply();
            refreshUi();
        });
        add(cfgCard, resBtn, 10);

        fpsBtn = btn("", 0xff313a56, TEXT);
        fpsBtn.setOnClickListener(v -> {
            prefs().edit().putBoolean("fps_60", !prefs().getBoolean("fps_60", true)).apply();
            refreshUi();
        });
        add(cfgCard, fpsBtn, 8);

        audioBtn = btn("", 0xff313a56, TEXT);
        audioBtn.setOnClickListener(v -> {
            prefs().edit().putBoolean("audio_on", !prefs().getBoolean("audio_on", true)).apply();
            refreshUi();
        });
        add(cfgCard, audioBtn, 8);

        bitrateBtn = btn("", 0xff313a56, TEXT);
        bitrateBtn.setOnClickListener(v -> {
            int cur = prefs().getInt("bitrate_mbps", 0);
            int idx = 0;
            for (int i = 0; i < BITRATES.length; i++) if (BITRATES[i] == cur) idx = i;
            prefs().edit().putInt("bitrate_mbps", BITRATES[(idx + 1) % BITRATES.length]).apply();
            refreshUi();
        });
        add(cfgCard, bitrateBtn, 8);

        // Library card
        LinearLayout libCard = card();
        add(root, libCard, 16);
        add(libCard, tv("Выбор игры для очков", 14, MUTED, true), 0);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        searchEt = new EditText(this);
        searchEt.setHint("Поиск игры…");
        searchEt.setHintTextColor(MUTED);
        searchEt.setTextColor(TEXT);
        searchEt.setSingleLine(true);
        searchEt.setPadding(dp(12), dp(10), dp(12), dp(10));
        searchEt.setBackground(bg(0xff141826, 12));
        row.addView(searchEt, new LinearLayout.LayoutParams(0, -2, 1f));
        Button sBtn = btn("Найти", 0xff313a56, TEXT);
        sBtn.setOnClickListener(v -> loadGamesAsync(searchEt.getText().toString()));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -2);
        lp.leftMargin = dp(8);
        row.addView(sBtn, lp);
        add(libCard, row, 10);

        Button myBtn = btn("Моя библиотека", 0xff313a56, TEXT);
        myBtn.setOnClickListener(v -> loadGamesAsync(null));
        add(libCard, myBtn, 8);

        libraryTv = tv("Войдите в аккаунт Boosteroid", 13, MUTED, false);
        add(libCard, libraryTv, 8);

        gamesBox = new LinearLayout(this);
        gamesBox.setOrientation(LinearLayout.VERTICAL);
        add(libCard, gamesBox, 6);
    }

    private void refreshUi() {
        boolean logged = cloud.isLoggedIn();
        if (logged) {
            String who = !cloud.session.nickname.isEmpty() ? cloud.session.nickname
                    : (!cloud.session.email.isEmpty() ? cloud.session.email : "Аккаунт подключён");
            accountTv.setText("Вход выполнен: " + who);
            qrBtn.setVisibility(View.GONE);
            passBtn.setVisibility(View.GONE);
            logoutBtn.setVisibility(View.VISIBLE);
        } else {
            accountTv.setText("Не выполнен вход");
            qrBtn.setVisibility(View.VISIBLE);
            passBtn.setVisibility(View.VISIBLE);
            logoutBtn.setVisibility(View.GONE);
        }

        SharedPreferences p = prefs();
        resBtn.setText("Разрешение: " + (p.getBoolean("res_1080", true) ? "1080p (Full HD)" : "720p"));
        fpsBtn.setText("Частота: " + (p.getBoolean("fps_60", true) ? "60 fps" : "30 fps"));
        audioBtn.setText("Звук Opus: " + (p.getBoolean("audio_on", true) ? "В динамиках очков" : "Выкл"));
        int mbps = p.getInt("bitrate_mbps", 0);
        bitrateBtn.setText("Битрейт: " + (mbps == 0 ? "Авто" : mbps + " Мбит/с"));

        selectedTv.setText(selectedAppId > 0
                ? ("Выбрана игра: " + selectedTitle + " (#" + selectedAppId + ")")
                : "Выберите игру ниже, затем откройте «Boosteroid» в очках");
        refreshBridgeStatus();
    }

    private void refreshBridgeStatus() {
        if (bridge == null) return;
        boolean padLinked = bridge.isGlassesGamepadLinked();
        String syncStr = bridge.lastSyncMs() > 0 ? "токены переданы очкам" : "ожидание очков (:27196)";
        bridgeTv.setText(String.format(Locale.ROOT, "Мост: %s · Геймпад: %s (%d пак.)",
                syncStr, padLinked ? "подключён к очкам" : "ожидание игры", bridge.packetsSent()));
    }

    // ---- Auth ----

    private void startBrowserLogin() {
        String code = cloud.newQrCode();
        String url = cloud.qrUrl(code);
        final boolean[] cancelled = {false};

        AlertDialog dlg = new AlertDialog.Builder(this)
                .setTitle("Вход в Boosteroid")
                .setMessage("Подтвердите вход в открывшемся браузере — токены подхватятся автоматически и передадутся очкам.")
                .setPositiveButton("Открыть браузер", null)
                .setNegativeButton("Отмена", (d, w) -> cancelled[0] = true)
                .setOnCancelListener(d -> cancelled[0] = true)
                .create();
        dlg.setOnShowListener(d -> dlg.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url))); } catch (Exception ignored) {}
        }));
        dlg.show();
        try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url))); } catch (Exception ignored) {}

        new Thread(() -> {
            long until = System.currentTimeMillis() + 300_000L;
            while (!cancelled[0] && System.currentTimeMillis() < until) {
                BoosteroidCloud.QrResult r = cloud.pollQr(code);
                if (r == BoosteroidCloud.QrResult.SUCCEEDED) {
                    cloud.fetchProfile();
                    saveSession();
                    runOnUiThread(() -> {
                        dlg.dismiss();
                        refreshUi();
                        loadGamesAsync(null);
                        Toast.makeText(this, "Вход выполнен!", Toast.LENGTH_SHORT).show();
                    });
                    return;
                }
                if (r == BoosteroidCloud.QrResult.EXPIRED || r == BoosteroidCloud.QrResult.ERROR) {
                    String err = cloud.lastError;
                    runOnUiThread(() -> {
                        dlg.dismiss();
                        Toast.makeText(this, "Ошибка входа: " + err, Toast.LENGTH_LONG).show();
                    });
                    return;
                }
                try { Thread.sleep(2500); } catch (InterruptedException e) { return; }
            }
        }, "qr-poll").start();
    }

    private void showPasswordLogin() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(12), dp(20), 0);
        EditText email = new EditText(this);
        email.setHint("Email");
        email.setInputType(InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS);
        EditText pass = new EditText(this);
        pass.setHint("Пароль");
        pass.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        box.addView(email);
        box.addView(pass);

        new AlertDialog.Builder(this)
                .setTitle("Вход по Email")
                .setView(box)
                .setPositiveButton("Войти", (d, w) -> {
                    String e = email.getText().toString().trim();
                    String p = pass.getText().toString();
                    if (e.isEmpty() || p.isEmpty()) return;
                    accountTv.setText("Выполняю вход…");
                    new Thread(() -> {
                        boolean ok = cloud.loginPassword(e, p);
                        if (ok) { cloud.fetchProfile(); saveSession(); }
                        String err = cloud.lastError;
                        runOnUiThread(() -> {
                            refreshUi();
                            if (ok) loadGamesAsync(null);
                            else Toast.makeText(this, "Ошибка: " + err, Toast.LENGTH_LONG).show();
                        });
                    }, "pass-login").start();
                })
                .setNegativeButton("Отмена", null)
                .show();
    }

    private void loadGamesAsync(String query) {
        if (!cloud.isLoggedIn()) return;
        libraryTv.setText(query == null ? "Загружаю библиотеку…" : "Ищу «" + query + "»…");
        new Thread(() -> {
            try {
                List<BoosteroidCloud.Game> list = cloud.fetchGames(query);
                saveSession();
                runOnUiThread(() -> {
                    games = list;
                    libraryTv.setText(list.isEmpty() ? "Ничего не найдено" : "Найдено игр: " + list.size());
                    renderGames();
                });
            } catch (IOException e) {
                runOnUiThread(() -> libraryTv.setText("Ошибка: " + e.getMessage()));
            }
        }, "games-load").start();
    }

    private void renderGames() {
        gamesBox.removeAllViews();
        int n = Math.min(games.size(), 60);
        for (int i = 0; i < n; i++) {
            BoosteroidCloud.Game g = games.get(i);
            String cap = g.title + (g.store.isEmpty() ? "" : " · " + g.store);
            Button b = btn(cap, g.id == selectedAppId ? 0xff2b5c49 : 0xff28304a,
                    g.id == selectedAppId ? ACCENT : TEXT);
            b.setOnClickListener(v -> {
                selectedAppId = g.id;
                selectedTitle = g.title;
                prefs().edit().putInt("selected_app_id", g.id).putString("selected_title", g.title).apply();
                refreshUi();
                renderGames();
                Toast.makeText(this, "Выбрано: " + g.title + ". Запустите Boosteroid в очках!", Toast.LENGTH_SHORT).show();
            });
            add(gamesBox, b, 8);
        }
    }

    // ---- Gamepad -> XPAD UDP to glasses ----

    private void toggleDim() {
        screenDimmed = !screenDimmed;
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = screenDimmed ? 0.01f : WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE;
        getWindow().setAttributes(lp);
        if (screenDimmed) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        dimBtn.setText(screenDimmed ? "Вернуть яркость экрана" : "Приглушить экран (режим геймпада)");
    }

    private void pulseGuide() {
        buttonsMask |= (1 << 16);
        flushGamepad();
        ui.postDelayed(() -> {
            buttonsMask &= ~(1 << 16);
            flushGamepad();
        }, 120);
    }

    private void flushGamepad() {
        if (bridge != null) bridge.sendGamepad(buttonsMask, lx, ly, rx, ry, l2, r2, hat);
    }

    private static int clampStick(float v) {
        if (Float.isNaN(v)) return 0;
        int i = Math.round(Math.max(-1f, Math.min(1f, v)) * 32767f);
        return Math.abs(i) < 2600 ? 0 : Math.max(-32767, Math.min(32767, i));
    }

    private static int trigAxis(float v) {
        if (Float.isNaN(v)) return -32767;
        float c = Math.max(0f, Math.min(1f, v));
        return Math.max(-32767, Math.min(32767, Math.round((c * 2f - 1f) * 32767f)));
    }

    private void updateHat() {
        int h = 0;
        if (dpadUp || hatY < -0.5f) h |= 1;
        if (dpadRight || hatX > 0.5f) h |= 2;
        if (dpadDown || hatY > 0.5f) h |= 4;
        if (dpadLeft || hatX < -0.5f) h |= 8;
        hat = h;
        flushGamepad();
    }

    private static int mapKey(int kc) {
        switch (kc) {
            case KeyEvent.KEYCODE_BUTTON_A: return 0;
            case KeyEvent.KEYCODE_BUTTON_B: return 1;
            case KeyEvent.KEYCODE_BUTTON_X: return 2;
            case KeyEvent.KEYCODE_BUTTON_Y: return 3;
            case KeyEvent.KEYCODE_BUTTON_L1: return 4;
            case KeyEvent.KEYCODE_BUTTON_R1: return 5;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 6;
            case KeyEvent.KEYCODE_BUTTON_START: return 7;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 8;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 9;
            case KeyEvent.KEYCODE_BUTTON_L2: return 10;
            case KeyEvent.KEYCODE_BUTTON_R2: return 11;
            case KeyEvent.KEYCODE_BUTTON_MODE: return 16;
            default: return -1;
        }
    }

    private static boolean isPad(int src) {
        return (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (src & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (bridge != null && bridge.isGlassesGamepadLinked() && isPad(event.getSource())) {
            boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
            int kc = event.getKeyCode();
            if (kc == KeyEvent.KEYCODE_DPAD_UP) { dpadUp = down; updateHat(); return true; }
            if (kc == KeyEvent.KEYCODE_DPAD_RIGHT) { dpadRight = down; updateHat(); return true; }
            if (kc == KeyEvent.KEYCODE_DPAD_DOWN) { dpadDown = down; updateHat(); return true; }
            if (kc == KeyEvent.KEYCODE_DPAD_LEFT) { dpadLeft = down; updateHat(); return true; }
            int bit = mapKey(kc);
            if (bit >= 0) {
                if (down) buttonsMask |= (1 << bit);
                else buttonsMask &= ~(1 << bit);
                if (bit == 10) l2 = down ? 32767 : -32767;
                if (bit == 11) r2 = down ? 32767 : -32767;
                flushGamepad();
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (bridge != null && bridge.isGlassesGamepadLinked()
                && (event.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            lx = clampStick(event.getAxisValue(MotionEvent.AXIS_X));
            ly = clampStick(event.getAxisValue(MotionEvent.AXIS_Y));
            float rxv = event.getAxisValue(MotionEvent.AXIS_Z);
            float ryv = event.getAxisValue(MotionEvent.AXIS_RZ);
            if (rxv == 0f && ryv == 0f) {
                rxv = event.getAxisValue(MotionEvent.AXIS_RX);
                ryv = event.getAxisValue(MotionEvent.AXIS_RY);
            }
            rx = clampStick(rxv);
            ry = clampStick(ryv);
            float lt = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
            float rt = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
            l2 = trigAxis(lt);
            r2 = trigAxis(rt);
            if (lt > 0.25f) buttonsMask |= (1 << 10); else buttonsMask &= ~(1 << 10);
            if (rt > 0.25f) buttonsMask |= (1 << 11); else buttonsMask &= ~(1 << 11);
            hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X);
            hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
            updateHat();
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }
}
