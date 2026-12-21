package org.xrealboosteroid;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.UUID;

final class BoosteroidCloud {
    static final String BASE_URL = "https://cloud.boosteroid.com";
    private static final int CLIENT_ID = 6;
    private static final String UA = "BoosteroidAndroidTVClient v.2.5.10.tv; Android 14; XREAL Boosteroid";

    static final class Session {
        String accessToken = "";
        String refreshToken = "";
        String userData = "";
        String deviceId = UUID.randomUUID().toString();
        String userId = "";
        String email = "";
        String nickname = "";
    }

    static final class Game {
        final int id;
        final String title;
        final String store;
        Game(int id, String title, String store) { this.id = id; this.title = title; this.store = store; }
    }

    enum QrResult { PENDING, SUCCEEDED, EXPIRED, ERROR }

    final Session session = new Session();
    volatile String lastError = "";

    boolean isLoggedIn() { return session.accessToken != null && !session.accessToken.isEmpty(); }

    String newQrCode() { return UUID.randomUUID().toString(); }

    String qrUrl(String code) {
        return BASE_URL + "/api/v1/auth/login/qr-code/validate?auth-code=" + enc(code);
    }

    QrResult pollQr(String code) {
        lastError = "";
        try {
            String body = Json.stringify(Json.obj("auth-code", code, "clientId", CLIENT_ID));
            Reply r = req("POST", "/api/v1/auth/login/qr-code/sync", body, false);
            if (r.status == 401 || r.status == 202 || r.status == 204) return QrResult.PENDING;
            if (r.status == 422) { lastError = "Код истёк"; return QrResult.EXPIRED; }
            if (r.status != 200) { lastError = errMsg(r.body, "HTTP " + r.status); return QrResult.ERROR; }
            return acceptAuth(r.body) ? QrResult.SUCCEEDED : QrResult.ERROR;
        } catch (IOException e) {
            lastError = e.getMessage();
            return QrResult.ERROR;
        }
    }

    boolean loginPassword(String email, String pass) {
        lastError = "";
        try {
            String body = Json.stringify(Json.obj("email", email, "password", pass, "clientId", CLIENT_ID));
            Reply r = req("POST", "/api/v1/auth/login", body, false);
            if (r.status < 200 || r.status >= 300) {
                lastError = errMsg(r.body, "HTTP " + r.status);
                return false;
            }
            return acceptAuth(r.body);
        } catch (IOException e) {
            lastError = e.getMessage();
            return false;
        }
    }

    boolean fetchProfile() {
        try {
            Reply r = authed("GET", "/api/v1/user", null);
            if (r.status != 200) return false;
            Map<String, Object> u = unwrap(Json.parse(r.body));
            if (u == null) return false;
            session.userId = Json.str(u, "id");
            session.email = Json.str(u, "email");
            session.nickname = Json.str(u, "nickname", "name");
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    List<Game> fetchGames(String query) throws IOException {
        String path = (query != null && !query.trim().isEmpty())
                ? "/api/v1/boostore/applications/search?name=" + enc(query.trim())
                : "/api/v1/boostore/applications/installed?page=1&paginate=100";
        Reply r = authed("GET", path, null);
        if (r.status != 200) throw new IOException(errMsg(r.body, "HTTP " + r.status));
        List<Game> out = new ArrayList<>();
        List<Object> arr = findArray(Json.parse(r.body), 0);
        if (arr == null) return out;
        Set<Integer> seen = new HashSet<>();
        for (Object item : arr) {
            Map<String, Object> raw = Json.asObj(item);
            if (raw == null) continue;
            Map<String, Object> src = raw;
            for (String k : new String[]{"application", "app", "game"}) {
                Map<String, Object> sub = Json.asObj(raw.get(k));
                if (sub != null) { src = sub; break; }
            }
            int id = Json.intVal(src, 0, "id", "appId", "applicationId");
            if (id <= 0) id = Json.intVal(raw, 0, "id", "appId", "applicationId");
            if (id <= 0 || !seen.add(id)) continue;
            String title = Json.str(src, "name", "title", "displayName");
            if (title.isEmpty()) title = "Game #" + id;
            String store = "";
            Object st = src.get("store");
            if (st instanceof String) store = (String) st;
            else if (Json.asObj(st) != null) store = Json.str(Json.asObj(st), "name", "title");
            out.add(new Game(id, title, store));
        }
        return out;
    }

    private boolean acceptAuth(String body) {
        Map<String, Object> p = unwrap(Json.parse(body));
        if (p == null) { lastError = "Некорректный JSON"; return false; }
        String acc = Json.str(p, "access_token", "accessToken");
        if (acc.isEmpty()) { lastError = "Нет access_token"; return false; }
        session.accessToken = acc;
        String ref = Json.str(p, "refresh_token", "refreshToken");
        if (!ref.isEmpty()) session.refreshToken = ref;
        String ud = Json.str(p, "authorization_data", "authorizationData", "user_data");
        if (ud.isEmpty() && Json.asObj(p.get("user_data")) != null) {
            ud = Json.str(Json.asObj(p.get("user_data")), "authorization_data", "authorizationData");
        }
        if (!ud.isEmpty()) session.userData = ud;
        return true;
    }

    private boolean refresh() {
        if (session.refreshToken.isEmpty()) return false;
        try {
            Reply r = req("POST", "/api/v1/auth/refresh-token",
                    Json.stringify(Json.obj("refresh_token", session.refreshToken)), false);
            return r.status == 200 && acceptAuth(r.body);
        } catch (IOException e) { return false; }
    }

    private Reply authed(String method, String path, String body) throws IOException {
        Reply r = req(method, path, body, true);
        if (r.status == 401 && refresh()) r = req(method, path, body, true);
        return r;
    }

    private static final class Reply {
        final int status;
        final String body;
        Reply(int s, String b) { status = s; body = b; }
    }

    private Reply req(String method, String path, String body, boolean auth) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(BASE_URL + path).openConnection();
        c.setConnectTimeout(12_000);
        c.setReadTimeout(20_000);
        c.setRequestMethod(method);
        c.setRequestProperty("Accept", "application/json");
        c.setRequestProperty("User-Agent", UA);
        c.setRequestProperty("Device-Name", "XREAL Boosteroid Phone");
        c.setRequestProperty("Device-Uniq-Id", session.deviceId);
        c.setRequestProperty("Nonce", "0");
        c.setRequestProperty("Cookie", "boosteroid_entrypoint_source=1;boosteroid_entrypoint_page=1");
        if (auth && !session.accessToken.isEmpty()) {
            String t = session.accessToken.trim();
            if (t.toLowerCase(Locale.ROOT).startsWith("bearer ")) t = t.substring(7).trim();
            c.setRequestProperty("Authorization", "Bearer " + t);
        }
        if (auth && !session.userData.isEmpty()) {
            c.setRequestProperty("Authorization-Data", session.userData);
        }
        if (body != null) {
            c.setRequestProperty("Content-Type", "application/json");
            c.setDoOutput(true);
            byte[] b = body.getBytes(StandardCharsets.UTF_8);
            c.setFixedLengthStreamingMode(b.length);
            try (OutputStream os = c.getOutputStream()) { os.write(b); }
        }
        int status = c.getResponseCode();
        InputStream is = status >= 400 ? c.getErrorStream() : c.getInputStream();
        String text = is == null ? "" : readAll(is);
        c.disconnect();
        return new Reply(status, text);
    }

    private static Map<String, Object> unwrap(Object root) {
        Map<String, Object> o = Json.asObj(root);
        if (o == null) return null;
        Map<String, Object> d = Json.asObj(o.get("data"));
        return d != null ? d : o;
    }

    private static List<Object> findArray(Object v, int depth) {
        if (depth > 6 || v == null) return null;
        if (v instanceof List<?>) return Json.asArr(v);
        Map<String, Object> o = Json.asObj(v);
        if (o == null) return null;
        for (String k : new String[]{"data", "applications", "games", "installed", "items"}) {
            Object ch = o.get(k);
            if (ch instanceof List<?>) return Json.asArr(ch);
            List<Object> f = findArray(ch, depth + 1);
            if (f != null) return f;
        }
        return null;
    }

    private static String errMsg(String body, String fb) {
        Map<String, Object> o = Json.asObj(Json.parse(body));
        if (o == null) return fb;
        String m = Json.str(o, "error_message", "message");
        return m.isEmpty() ? fb : m;
    }

    private static String enc(String s) {
        try { return URLEncoder.encode(s, "UTF-8"); } catch (Exception e) { return s; }
    }

    private static String readAll(InputStream is) throws IOException {
        try (InputStream in = is) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) >= 0) out.write(buf, 0, n);
            return out.toString(StandardCharsets.UTF_8.name());
        }
    }
}
