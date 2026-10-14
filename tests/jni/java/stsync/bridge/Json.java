package stsync.bridge;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// Minimal JSON reader used only by the JNI verification program.
//
// It exists so the verification can read the shared fixtures and compare them
// against the native side without adding a third-party dependency. The native
// side performs all canonical encoding.
final class Json {

    private final String text;
    private int index;

    private Json(String text) {
        this.text = text;
    }

    static Object parse(String text) {
        final Json reader = new Json(text);
        reader.skipWhitespace();
        final Object value = reader.readValue(0);
        reader.skipWhitespace();
        if (reader.index != text.length()) {
            throw new IllegalArgumentException("trailing content at offset " + reader.index);
        }
        return value;
    }

    @SuppressWarnings("unchecked")
    static Map<String, Object> asObject(Object value) {
        if (!(value instanceof Map)) {
            throw new IllegalArgumentException("expected a JSON object, got " + describe(value));
        }
        return (Map<String, Object>) value;
    }

    @SuppressWarnings("unchecked")
    static List<Object> asArray(Object value) {
        if (!(value instanceof List)) {
            throw new IllegalArgumentException("expected a JSON array, got " + describe(value));
        }
        return (List<Object>) value;
    }

    static String asString(Object value) {
        if (!(value instanceof String)) {
            throw new IllegalArgumentException("expected a JSON string, got " + describe(value));
        }
        return (String) value;
    }

    static String string(Map<String, Object> object, String key) {
        final Object value = object.get(key);
        return value instanceof String ? (String) value : null;
    }

    static boolean bool(Map<String, Object> object, String key, boolean fallback) {
        final Object value = object.get(key);
        return value instanceof Boolean ? (Boolean) value : fallback;
    }

    static long number(Map<String, Object> object, String key, long fallback) {
        final Object value = object.get(key);
        if (value instanceof Number) {
            return ((Number) value).longValue();
        }
        if (value instanceof String) {
            return Long.parseLong((String) value);
        }
        return fallback;
    }

    static String quote(String value) {
        final StringBuilder out = new StringBuilder(value.length() + 2);
        out.append('"');
        for (int position = 0; position < value.length(); ++position) {
            final char character = value.charAt(position);
            switch (character) {
                case '"':
                    out.append("\\\"");
                    break;
                case '\\':
                    out.append("\\\\");
                    break;
                case '\n':
                    out.append("\\n");
                    break;
                case '\r':
                    out.append("\\r");
                    break;
                case '\t':
                    out.append("\\t");
                    break;
                default:
                    if (character < 0x20) {
                        out.append(String.format("\\u%04x", (int) character));
                    } else {
                        out.append(character);
                    }
                    break;
            }
        }
        out.append('"');
        return out.toString();
    }

    private static String describe(Object value) {
        return value == null ? "null" : value.getClass().getSimpleName();
    }

    private Object readValue(int depth) {
        if (depth > 128) {
            throw new IllegalArgumentException("JSON nesting is too deep");
        }
        if (index >= text.length()) {
            throw new IllegalArgumentException("unexpected end of JSON input");
        }
        switch (text.charAt(index)) {
            case '{':
                return readObject(depth);
            case '[':
                return readArray(depth);
            case '"':
                return readString();
            case 't':
                expectLiteral("true");
                return Boolean.TRUE;
            case 'f':
                expectLiteral("false");
                return Boolean.FALSE;
            case 'n':
                expectLiteral("null");
                return null;
            default:
                return readNumber();
        }
    }

    private Map<String, Object> readObject(int depth) {
        final Map<String, Object> result = new LinkedHashMap<>();
        ++index;  // '{'
        skipWhitespace();
        if (peek() == '}') {
            ++index;
            return result;
        }
        while (true) {
            skipWhitespace();
            final String key = readString();
            skipWhitespace();
            if (peek() != ':') {
                throw new IllegalArgumentException("expected ':' at offset " + index);
            }
            ++index;
            skipWhitespace();
            result.put(key, readValue(depth + 1));
            skipWhitespace();
            final char separator = peek();
            if (separator == ',') {
                ++index;
                continue;
            }
            if (separator == '}') {
                ++index;
                return result;
            }
            throw new IllegalArgumentException("expected ',' or '}' at offset " + index);
        }
    }

    private List<Object> readArray(int depth) {
        final List<Object> result = new ArrayList<>();
        ++index;  // '['
        skipWhitespace();
        if (peek() == ']') {
            ++index;
            return result;
        }
        while (true) {
            skipWhitespace();
            result.add(readValue(depth + 1));
            skipWhitespace();
            final char separator = peek();
            if (separator == ',') {
                ++index;
                continue;
            }
            if (separator == ']') {
                ++index;
                return result;
            }
            throw new IllegalArgumentException("expected ',' or ']' at offset " + index);
        }
    }

    private String readString() {
        if (peek() != '"') {
            throw new IllegalArgumentException("expected a string at offset " + index);
        }
        ++index;
        final StringBuilder out = new StringBuilder();
        while (true) {
            if (index >= text.length()) {
                throw new IllegalArgumentException("unterminated string");
            }
            final char character = text.charAt(index++);
            if (character == '"') {
                return out.toString();
            }
            if (character != '\\') {
                out.append(character);
                continue;
            }
            if (index >= text.length()) {
                throw new IllegalArgumentException("unterminated escape sequence");
            }
            final char escape = text.charAt(index++);
            switch (escape) {
                case '"':
                    out.append('"');
                    break;
                case '\\':
                    out.append('\\');
                    break;
                case '/':
                    out.append('/');
                    break;
                case 'b':
                    out.append('\b');
                    break;
                case 'f':
                    out.append('\f');
                    break;
                case 'n':
                    out.append('\n');
                    break;
                case 'r':
                    out.append('\r');
                    break;
                case 't':
                    out.append('\t');
                    break;
                case 'u':
                    if (index + 4 > text.length()) {
                        throw new IllegalArgumentException("truncated \\u escape at offset " + index);
                    }
                    out.append((char) Integer.parseInt(text.substring(index, index + 4), 16));
                    index += 4;
                    break;
                default:
                    throw new IllegalArgumentException("unknown escape \\" + escape);
            }
        }
    }

    private Object readNumber() {
        final int start = index;
        while (index < text.length()) {
            final char character = text.charAt(index);
            final boolean part = (character >= '0' && character <= '9') || character == '-'
                    || character == '+' || character == '.' || character == 'e' || character == 'E';
            if (!part) {
                break;
            }
            ++index;
        }
        final String literal = text.substring(start, index);
        if (literal.isEmpty()) {
            throw new IllegalArgumentException("expected a value at offset " + start);
        }
        if (literal.indexOf('.') < 0 && literal.indexOf('e') < 0 && literal.indexOf('E') < 0) {
            return Long.parseLong(literal);
        }
        return Double.parseDouble(literal);
    }

    private void expectLiteral(String literal) {
        if (!text.startsWith(literal, index)) {
            throw new IllegalArgumentException("expected " + literal + " at offset " + index);
        }
        index += literal.length();
    }

    private char peek() {
        if (index >= text.length()) {
            throw new IllegalArgumentException("unexpected end of JSON input");
        }
        return text.charAt(index);
    }

    private void skipWhitespace() {
        while (index < text.length()) {
            final char character = text.charAt(index);
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                ++index;
                continue;
            }
            break;
        }
    }
}