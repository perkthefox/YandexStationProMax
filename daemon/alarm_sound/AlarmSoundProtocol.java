import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// IO SDK 3.367.25. Fixed alarm and smart-home intents and a per-request callback.
// There is intentionally no "send arbitrary query" operation.
final class AlarmSoundProtocol {
    static final String SETTINGS = "/data/user/0/com.yandex.io.sdk/files/data/data/alarmSoundSettings.dat";
    static final String UPDATE = "alarm_sound_settings_update_directive";
    static final String ADD = "alarm_add_directive";
    static final String CANCEL = "alarm_cancel_directive";
    static final String LEVEL = "alarm_update_sound_level_directive";
    static final byte[] ACK = {8, 1};
    private static final Pattern TITLE = Pattern.compile("[\\p{L}\\p{M}0-9 '&-]{1,80}");
    private static final Pattern COMMAND = Pattern.compile(
        "(?:^|[ -])(?:будильни\\p{L}*|таймер\\p{L}*|завтра|сегодня|послезавтра|через|утра|вечера|часов?|" +
        "поставь|поставить|ставь|разбуди|удали|отмени|отключи|включи|выключи|запусти|сбрось|поменяй|" +
        "установи|перенеси|открой|закрой|позвони|скажи|отправь|алиса|яндекс|alarm|timer|cancel|delete|set)(?:$|[ -])");

    static String phrase(String action, String title) {
        if (schedule(action)) {
            boolean create = action.equals("create");
            boolean enable = action.equals("enable");
            String verb = create ? "Поставь" : enable ? "Включи" : "Выключи";
            if (!create && title.equals("all")) return verb + " все будильники";
            String[] times = title.split(",", -1);
            if (times.length == 0 || times.length > 10) return null;
            StringBuilder query = new StringBuilder(verb);
            query.append(times.length == 1 ? " будильник на " : " будильники на ");
            for (int i = 0; i < times.length; i++) {
                if (!times[i].matches("(?:[01][0-9]|2[0-3]):[0-5][0-9]")) return null;
                if (i > 0) query.append(i + 1 == times.length ? " и " : ", ");
                query.append(times[i]);
            }
            return query.toString();
        }
        if (action.equals("volume") && title.matches("[1-9][0-9]?|100"))
            return "Поставь громкость будильника на " + title + " процентов";
        if (action.equals("reset") && title.isEmpty()) return "Верни стандартную мелодию будильника";
        if (!action.equals("set") || !TITLE.matcher(title).matches()) return null;
        String name = title.trim().replaceAll(" +", " ");
        if (!name.matches(".*\\p{L}.*") || COMMAND.matcher(name.toLowerCase(Locale.ROOT)).find()) return null;
        return "Поставь " + name + " на будильник";
    }

    static boolean schedule(String action) {
        return action.equals("create") || action.equals("enable") || action.equals("disable");
    }

    // Unicode word boundaries differ between Android and newer host JDKs.
    // Target names permit only spaces and hyphens as word separators.
    private static final Pattern HOME_COMMAND = Pattern.compile(
        "(?:^|[ -])(?:и|затем|ещё|включи|выключи|открой|закрой|запусти|останови|поставь|позвони|скажи|разблокируй)(?:$|[ -])");
    private static final Pattern UNSCOPED = Pattern.compile(
        "(?:^|[ -])(?:все|всё|весь|вся|всех|всю|потом|также|еще|или|сделай|измени|прибавь|убавь|увеличь|уменьши)(?:$|[ -])");

    static boolean homeTarget(String name) {
        return name.matches("[\\p{L}0-9 -]{2,90}") &&
            !HOME_COMMAND.matcher(name.toLowerCase(Locale.ROOT)).find();
    }

    // Keep room qualifiers and model names verbatim. Only inflect a known
    // leading noun, never infer a device or a room from a free-form phrase.
    static String parameterQuestion(String kind, String target) {
        String name = target.toLowerCase(Locale.ROOT);
        if (!homeTarget(name) || !name.equals(name.trim()) || !name.matches(".*\\p{L}.*") ||
            COMMAND.matcher(name).find() || UNSCOPED.matcher(name).find())
            return null;
        if ("brightness".equals(kind)) {
            String noun = name.split(" ", 2)[0];
            String rest = name.substring(noun.length());
            switch (noun) {
                case "светильник": case "торшер": case "свет": case "ночник":
                    return "Какая яркость у " + noun + "а" + rest + "?";
                case "лампа": case "люстра": case "лента":
                    return "Какая яркость у " + noun.substring(0,noun.length()-1) + "ы" + rest + "?";
                case "лампочка": case "подсветка":
                    return "Какая яркость у " + noun.substring(0,noun.length()-1) + "и" + rest + "?";
                default: return "Какая яркость у устройства " + name + "?";
            }
        }
        if ("temperature".equals(kind)) {
            String ac = "кондиционер";
            String at = name.equals(ac) || name.startsWith(ac + " ") ?
                ac + "е" + name.substring(ac.length()) : "устройстве " + name;
            return "Какая температура установлена на " + at + "?";
        }
        return null;
    }

    // A single, typed reading only. A temperature reply does not establish
    // whether the device returned a set point or a measured temperature.
    static Double parameterValue(String kind, String text) {
        if (text == null || text.length() > 128) return null;
        String value = text.trim().toLowerCase(Locale.ROOT)
            .replace('\u00a0',' ').replace('\u202f',' ').replaceAll(" +"," ");
        String separator = "(?: |: ?| [–—-] )";
        String number = "([0-9]{1,3}(?:[.,][0-9]{1,2})?)";
        String pattern;
        if ("brightness".equals(kind))
            pattern = "яркость" + separator + number + "(?: ?%| процент(?:а|ов)?)\\.?";
        else if ("temperature".equals(kind))
            pattern = "температура" + separator + "([-−]?)" + number + "(?: ?° ?[cс]| градус(?:а|ов)? цельсия)\\.?";
        else return null;
        Matcher m = Pattern.compile(pattern).matcher(value);
        if (!m.matches()) return null;
        double n = Double.parseDouble(m.group(m.groupCount()).replace(',','.'));
        if (n > 100) return null;
        return m.groupCount() == 2 && !m.group(1).isEmpty() ? -n : n;
    }

    private static void put(ByteArrayOutputStream out, int field, byte[] value) {
        out.write((field << 3) | 2);
        int n = value.length;
        while (n >= 128) {
            out.write((n & 127) | 128);
            n >>>= 7;
        }
        out.write(n);
        out.write(value, 0, value.length);
    }

    // ExecuteDirectivesRequest. Stop the active alarm player only. No
    // conversational event, free-form command or change to future occurrences.
    static byte[] stopPlayer(byte[] id) {
        ByteArrayOutputStream entity = new ByteArrayOutputStream();
        put(entity, 1, "alarm_stop_directive".getBytes(StandardCharsets.US_ASCII));
        put(entity, 2, "client_action".getBytes(StandardCharsets.US_ASCII));
        put(entity, 3, "{\"name\":\"stop_alarm_capability_directive\",\"stop_media\":true}".getBytes(StandardCharsets.US_ASCII));
        entity.write(32); entity.write(1); // ignoreAnswer
        ByteArrayOutputStream source = new ByteArrayOutputStream();
        source.write(8); source.write(5);
        source.write(16); source.write(1);
        source.write(24); source.write(1);
        put(source, 4, id);
        ByteArrayOutputStream execute = new ByteArrayOutputStream();
        put(execute, 1, entity.toByteArray());
        put(execute, 2, source.toByteArray());
        ByteArrayOutputStream message = new ByteArrayOutputStream();
        put(message, 14, execute.toByteArray());
        return message.toByteArray();
    }

    static byte[] encode(String phrase, byte[] id) {
        return encode(phrase, id, true);
    }

    static byte[] encode(String phrase, byte[] id, boolean parallel) {
        ByteArrayOutputStream query = new ByteArrayOutputStream();
        // Titles pass the character whitelist in phrase(), so they cannot
        // contain JSON escapes or quotes. Never accept an externally supplied event.
        String event = "{\"type\":\"text_input\",\"text\":\"" + phrase + "\"}";
        put(query, 1, event.getBytes(StandardCharsets.UTF_8));
        put(query, 2, id);
        ByteArrayOutputStream message = new ByteArrayOutputStream();
        query.write(24); query.write(1); // isSilent
        // The parallel context sees alarms but not the signed-in smart home.
        query.write(32); query.write(parallel ? 1 : 0); // isParallel
        put(message, 9, query.toByteArray());
        return message.toByteArray();
    }

    // Only the length-delimited envelopes are needed. Reject unknown wire types,
    // oversized lengths and truncation rather than guessing at newer schemas.
    static byte[] field(byte[] message, int wanted) {
        int p = 0;
        while (p < message.length) {
            int tag = message[p++] & 255;
            if (tag >= 128 || (tag & 7) != 2 || tag < 8) throw new IllegalArgumentException();
            int len = 0;
            for (int shift = 0; ; shift += 7) {
                if (p >= message.length || shift > 14) throw new IllegalArgumentException();
                int b = message[p++] & 255;
                len |= (b & 127) << shift;
                if (b < 128) break;
            }
            if (len > message.length - p) throw new IllegalArgumentException();
            if ((tag >>> 3) == wanted) return Arrays.copyOfRange(message, p, p + len);
            p += len;
        }
        return null;
    }

    enum Result { WAIT, UPDATE_SENT, FAILED }

    static Result response(byte[] message, byte[] id, String expected) {
        byte[] callback = field(message, 3);
        if (callback == null || !Arrays.equals(id, field(callback, 1))) return Result.WAIT;
        if (field(callback, 4) != null) return Result.FAILED;
        byte[] success = field(callback, 3);
        if (success == null) return Result.WAIT;
        byte[] data = field(success, 3);
        if (data == null) data = field(success, 2);
        return data != null && new String(data, StandardCharsets.ISO_8859_1).contains(expected)
            ? Result.UPDATE_SENT : Result.FAILED;
    }

    // TSoundLevelInfo.max_percent_sound_level (fixed32) preserves the exact
    // percentage even when MaxSoundLevel is quantized to a whole step.
    static boolean volumeMatches(byte[] settings, int percent) {
        byte[] level = field(settings, 1);
        if (level == null) return false;
        int pos = 0;
        while (pos < level.length) {
            int tag = level[pos++] & 255;
            if (tag == 45 && pos + 4 <= level.length) {
                int bits = 0;
                for (int i = 0; i < 4; i++) bits |= (level[pos+i] & 255) << (8*i);
                return Float.intBitsToFloat(bits) == percent;
            }
            if ((tag & 7) == 5) pos += 4;
            else if ((tag & 7) == 0) {
                while (pos < level.length && level[pos++] < 0) {}
            } else return false;
        }
        return false;
    }

    static boolean matches(byte[] settings, boolean reset) {
        byte[] volume = field(settings, 1);
        byte[] sound = field(settings, 2);
        return volume != null && volume.length > 0 &&
            (reset ? sound == null : sound != null && sound.length > 0);
    }
}
