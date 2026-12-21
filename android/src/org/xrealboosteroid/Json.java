package org.xrealboosteroid;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

final class Json {
    private final String s;
    private int pos;

    private Json(String s) { this.s = s; }

    static Object parse(String text) {
        if (text == null) return null;
        Json p = new Json(text);
        p.ws();
        if (p.pos >= p.s.length()) return null;
        try { return p.val(0); } catch (RuntimeException e) { return null; }
    }

    @SuppressWarnings("unchecked")
    static Map<String, Object> asObj(Object v) { return v instanceof Map ? (Map<String, Object>) v : null; }

    @SuppressWarnings("unchecked")
    static List<Object> asArr(Object v) { return v instanceof List ? (List<Object>) v : null; }

    static String str(Map<String, Object> o, String... keys) {
        if (o == null) return "";
        for (String k : keys) {
            Object v = o.get(k);
            if (v instanceof String && !((String) v).isEmpty()) return (String) v;
            if (v instanceof Number) return v.toString();
        }
        return "";
    }

    static int intVal(Map<String, Object> o, int def, String... keys) {
        if (o == null) return def;
        for (String k : keys) {
            Object v = o.get(k);
            if (v instanceof Number) return ((Number) v).intValue();
            if (v instanceof String) {
                try { return Integer.parseInt(((String) v).trim()); } catch (NumberFormatException ignored) {}
            }
        }
        return def;
    }

    static Map<String, Object> obj(Object... kv) {
        Map<String, Object> m = new LinkedHashMap<>();
        for (int i = 0; i + 1 < kv.length; i += 2) m.put(String.valueOf(kv[i]), kv[i + 1]);
        return m;
    }

    static String stringify(Object v) {
        StringBuilder sb = new StringBuilder();
        write(sb, v);
        return sb.toString();
    }

    private static void write(StringBuilder sb, Object v) {
        if (v == null) sb.append("null");
        else if (v instanceof String) writeStr(sb, (String) v);
        else if (v instanceof Boolean || v instanceof Number) sb.append(v);
        else if (v instanceof Map<?, ?>) {
            sb.append('{');
            boolean first = true;
            for (Map.Entry<?, ?> e : ((Map<?, ?>) v).entrySet()) {
                if (!first) sb.append(',');
                first = false;
                writeStr(sb, String.valueOf(e.getKey()));
                sb.append(':');
                write(sb, e.getValue());
            }
            sb.append('}');
        } else if (v instanceof List<?>) {
            sb.append('[');
            boolean first = true;
            for (Object it : (List<?>) v) {
                if (!first) sb.append(',');
                first = false;
                write(sb, it);
            }
            sb.append(']');
        } else writeStr(sb, String.valueOf(v));
    }

    private static void writeStr(StringBuilder sb, String str) {
        sb.append('"');
        for (int i = 0; i < str.length(); i++) {
            char c = str.charAt(i);
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) sb.append(String.format("\\u%04x", (int) c));
                    else sb.append(c);
            }
        }
        sb.append('"');
    }

    private Object val(int d) {
        if (d > 24) throw new IllegalStateException();
        ws();
        char c = s.charAt(pos);
        switch (c) {
            case '{': return readObj(d + 1);
            case '[': return readArr(d + 1);
            case '"': return readStr();
            case 't': pos += 4; return Boolean.TRUE;
            case 'f': pos += 5; return Boolean.FALSE;
            case 'n': pos += 4; return null;
            default: return readNum();
        }
    }

    private Map<String, Object> readObj(int d) {
        pos++;
        Map<String, Object> m = new LinkedHashMap<>();
        ws();
        if (pos < s.length() && s.charAt(pos) == '}') { pos++; return m; }
        while (pos < s.length()) {
            ws();
            String k = readStr();
            ws();
            if (s.charAt(pos++) != ':') throw new IllegalStateException();
            m.put(k, val(d));
            ws();
            char next = s.charAt(pos++);
            if (next == '}') return m;
            if (next != ',') throw new IllegalStateException();
        }
        throw new IllegalStateException();
    }

    private List<Object> readArr(int d) {
        pos++;
        List<Object> l = new ArrayList<>();
        ws();
        if (pos < s.length() && s.charAt(pos) == ']') { pos++; return l; }
        while (pos < s.length()) {
            l.add(val(d));
            ws();
            char next = s.charAt(pos++);
            if (next == ']') return l;
            if (next != ',') throw new IllegalStateException();
        }
        throw new IllegalStateException();
    }

    private String readStr() {
        if (s.charAt(pos++) != '"') throw new IllegalStateException();
        StringBuilder sb = new StringBuilder();
        while (pos < s.length()) {
            char c = s.charAt(pos++);
            if (c == '"') return sb.toString();
            if (c == '\\') {
                char e = s.charAt(pos++);
                switch (e) {
                    case '"': sb.append('"'); break;
                    case '\\': sb.append('\\'); break;
                    case '/': sb.append('/'); break;
                    case 'n': sb.append('\n'); break;
                    case 'r': sb.append('\r'); break;
                    case 't': sb.append('\t'); break;
                    case 'u':
                        sb.append((char) Integer.parseInt(s.substring(pos, pos + 4), 16));
                        pos += 4;
                        break;
                    default: sb.append(e);
                }
            } else sb.append(c);
        }
        throw new IllegalStateException();
    }

    private Number readNum() {
        int st = pos;
        if (s.charAt(pos) == '-') pos++;
        while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
        boolean fl = false;
        if (pos < s.length() && s.charAt(pos) == '.') {
            fl = true; pos++;
            while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
        }
        if (pos < s.length() && (s.charAt(pos) == 'e' || s.charAt(pos) == 'E')) {
            fl = true; pos++;
            if (pos < s.length() && (s.charAt(pos) == '+' || s.charAt(pos) == '-')) pos++;
            while (pos < s.length() && Character.isDigit(s.charAt(pos))) pos++;
        }
        String sub = s.substring(st, pos);
        if (fl) return Double.parseDouble(sub);
        try { return Long.parseLong(sub); } catch (NumberFormatException e) { return Double.parseDouble(sub); }
    }

    private void ws() {
        while (pos < s.length() && (s.charAt(pos) == ' ' || s.charAt(pos) == '\t'
                || s.charAt(pos) == '\r' || s.charAt(pos) == '\n')) pos++;
    }
}
