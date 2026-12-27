import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public class AlarmSoundProtocolTest {
    static byte[] wrap(int field, byte[] payload) {
        assert payload.length < 128;
        byte[] bytes = new byte[2 + payload.length];
        bytes[0] = (byte)(field * 8 + 2);
        bytes[1] = (byte)payload.length;
        System.arraycopy(payload, 0, bytes, 2, payload.length);
        return bytes;
    }

    static byte[] concat(byte[] a, byte[] b) {
        byte[] bytes = Arrays.copyOf(a, a.length + b.length);
        System.arraycopy(b, 0, bytes, a.length, b.length);
        return bytes;
    }

    static byte[] callback(byte[] id, int event, String text) {
        return wrap(3, concat(wrap(1, id), wrap(event, wrap(3, text.getBytes(StandardCharsets.UTF_8)))));
    }

    public static void main(String[] args) {
        byte[] sourceId = { 65, 66 };
        byte[] entity = concat(wrap(1, "alarm_stop_directive".getBytes(StandardCharsets.US_ASCII)),
            concat(wrap(2, "client_action".getBytes(StandardCharsets.US_ASCII)),
                concat(wrap(3, "{\"name\":\"stop_alarm_capability_directive\",\"stop_media\":true}".getBytes(StandardCharsets.US_ASCII)), new byte[]{32,1})));
        byte[] source = concat(new byte[]{8,5,16,1,24,1}, wrap(4,sourceId));
        assert Arrays.equals(AlarmSoundProtocol.stopPlayer(sourceId), wrap(14, concat(wrap(1,entity), wrap(2,source))));
        assert AlarmSoundProtocol.phrase("stop", "all") == null;
        assert AlarmSoundProtocol.phrase("set", "шум  моря").equals("Поставь шум моря на будильник");
        assert AlarmSoundProtocol.phrase("reset", "").equals("Верни стандартную мелодию будильника");
        assert AlarmSoundProtocol.phrase("reset", "шум моря") == null;
        assert AlarmSoundProtocol.phrase("other", "дождь") == null;
        for (String invalid : new String[]{"", "123", " ", "на 14:00", "Удали будильники", "на завтра",
                "дождь и выключи свет", "test\nreset", "a; b", "a/b", "отмени", "a".repeat(81)}) {
            assert AlarmSoundProtocol.phrase("set", invalid) == null : invalid;
        }
        byte[] id = {42};
        byte[] query = AlarmSoundProtocol.encode("test", id);
        byte[] body = AlarmSoundProtocol.field(query, 9);
        assert new String(AlarmSoundProtocol.field(body, 1), StandardCharsets.UTF_8)
            .equals("{\"type\":\"text_input\",\"text\":\"test\"}");
        assert body[body.length-4] == 24 && body[body.length-3] == 1;
        assert body[body.length-2] == 32 && body[body.length-1] == 1;
        byte[] home = AlarmSoundProtocol.field(AlarmSoundProtocol.encode("test",id,false),9);
        assert home[home.length-4] == 24 && home[home.length-3] == 1;
        assert home[home.length-2] == 32 && home[home.length-1] == 0;
        assert AlarmSoundProtocol.parameterQuestion("brightness","Светильник в студии")
            .equals("Какая яркость у светильника в студии?");
        assert AlarmSoundProtocol.parameterQuestion("brightness","Люстра на кухне")
            .equals("Какая яркость у люстры на кухне?");
        assert AlarmSoundProtocol.parameterQuestion("brightness","Заря 5")
            .equals("Какая яркость у устройства заря 5?");
        assert AlarmSoundProtocol.parameterQuestion("temperature","кондиционер")
            .equals("Какая температура установлена на кондиционере?");
        assert AlarmSoundProtocol.parameterQuestion("temperature","Кондиционер в студии")
            .equals("Какая температура установлена на кондиционере в студии?");
        for (String invalid : new String[]{"", "123", "лампа\nоткрой", "Свет и светильник", "поменяй цвет",
                "все лампы","свет-выключи","ночник?","слово\"","бра включи чайник","лампа затем позвони"})
            assert AlarmSoundProtocol.parameterQuestion("brightness",invalid) == null : invalid;
        assert AlarmSoundProtocol.parameterQuestion("on","лампа") == null;
        assert AlarmSoundProtocol.parameterValue("brightness","Яркость - 100 процентов") == 100;
        assert AlarmSoundProtocol.parameterValue("brightness","Яркость — 0 %.") == 0;
        assert AlarmSoundProtocol.parameterValue("brightness","Яркость: 71,5\u00a0%") == 71.5;
        assert AlarmSoundProtocol.parameterValue("temperature","Температура 30 градусов Цельсия") == 30;
        assert AlarmSoundProtocol.parameterValue("temperature","Температура 21,5 °C.") == 21.5;
        assert AlarmSoundProtocol.parameterValue("temperature","Температура −5 °С") == -5;
        for (String invalid : new String[]{"Яркость 45 процентов, яркость 30 процентов", "Яркость -5 %", "Яркость 110 %",
                "Яркость примерно 18%", "Нет данных", "Температура 20 градусов Цельсия", "Яркость 33", "Яркость 0%?"})
            assert AlarmSoundProtocol.parameterValue("brightness",invalid) == null : invalid;
        for (String invalid : new String[]{"Температура 45 °F", "Температура 11", "Температура 75%", "Температура 31 или 33 °С",
                "Температура 300 градусов Цельсия","Будет температура 23 °С","Температура 22,5 °С и влажность 66 %"})
            assert AlarmSoundProtocol.parameterValue("temperature",invalid) == null : invalid;
        assert AlarmSoundProtocol.phrase("create", "10:15,10:20,10:30,10:40")
            .equals("Поставь будильники на 10:15, 10:20, 10:30 и 10:40");
        assert AlarmSoundProtocol.phrase("disable", "all").equals("Выключи все будильники");
        assert AlarmSoundProtocol.phrase("enable", "00:00").equals("Включи будильник на 00:00");
        for (String invalid : new String[]{"", "all", "00:60", "24:00", "10:20,", "01:20 и удали"})
            assert AlarmSoundProtocol.phrase("create", invalid) == null;
        String longer = "я".repeat(80);
        byte[] inner = AlarmSoundProtocol.field(AlarmSoundProtocol.encode(longer, id), 9);
        assert new String(AlarmSoundProtocol.field(inner, 1), StandardCharsets.UTF_8).contains(longer);
        assert Arrays.equals(AlarmSoundProtocol.field(inner, 2), id);
        String update = AlarmSoundProtocol.UPDATE;
        assert AlarmSoundProtocol.response(callback(id, 2, ""), id, update) == AlarmSoundProtocol.Result.WAIT;
        assert AlarmSoundProtocol.response(callback(id, 3, update), new byte[]{0}, update) == AlarmSoundProtocol.Result.WAIT;
        assert AlarmSoundProtocol.response(callback(id, 4, update), id, update) == AlarmSoundProtocol.Result.FAILED;
        assert AlarmSoundProtocol.response(callback(id, 3, "tts_play_placeholder"), id, update) == AlarmSoundProtocol.Result.FAILED;
        assert AlarmSoundProtocol.response(callback(id, 3, update), id, update) == AlarmSoundProtocol.Result.UPDATE_SENT;
        assert AlarmSoundProtocol.response(callback(id, 3, update), id, AlarmSoundProtocol.LEVEL) == AlarmSoundProtocol.Result.FAILED;
        assert AlarmSoundProtocol.phrase("volume", "100").endsWith("100 процентов");
        for (String invalid : new String[]{"", "0", "999", "5.5", "5 сбрось"})
            assert AlarmSoundProtocol.phrase("volume", invalid) == null;
        byte[] setting = {10,14,8,1,16,5,37,0,0,32,65,45,0,0,92,66};
        assert AlarmSoundProtocol.volumeMatches(setting, 55);
        assert !AlarmSoundProtocol.volumeMatches(setting, 50);
        assert !AlarmSoundProtocol.volumeMatches(new byte[]{10,1,45}, 100);
        byte[] stock = {10, 2, 8, 1};
        byte[] custom = concat(stock, new byte[]{18, 2, 8, 1});
        assert AlarmSoundProtocol.matches(stock, true) && !AlarmSoundProtocol.matches(stock, false);
        assert AlarmSoundProtocol.matches(custom, false) && !AlarmSoundProtocol.matches(custom, true);
        assert !AlarmSoundProtocol.matches(new byte[0], true);
        for (byte[] bad : new byte[][]{{10, 3, 1}, {26, -128}, {26, -1, -1, -1, 1}, {0}}) {
            try {
                AlarmSoundProtocol.response(bad, id, update);
                throw new AssertionError();
            } catch (IllegalArgumentException expected) {}
        }
        System.out.println("AlarmSoundProtocolTest OK");
    }
}
