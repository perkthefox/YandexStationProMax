import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.RemoteException;
import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

// Short-lived app_process client of the already published Station Max service.
// Does not start the factory assistant, change permissions or open a microphone.
public final class AlarmSound extends BroadcastReceiver {
    private static final String DESCRIPTOR = "ru.yandex.io.music.ipc.QuasarBinderClient";
    private static final int SEND = 3;
    private static final File SETTINGS = new File(AlarmSoundProtocol.SETTINGS);
    private static final int UNAVAILABLE = 2, INVALID = 3, UNCONFIRMED = 4;
    public void onReceive(Context context, Intent intent) {}

    private static class Callback extends Binder {
        final byte[] id = UUID.randomUUID().toString().getBytes(StandardCharsets.US_ASCII);
        final CountDownLatch done = new CountDownLatch(1);
        volatile boolean update;
        volatile byte[] homeReply;
        final String expected;
        Callback(String directive) { expected = directive; }

        @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
            if (code != SEND || reply == null) return super.onTransact(code, data, reply, flags);
            AlarmSoundProtocol.Result result = AlarmSoundProtocol.Result.FAILED;
            try {
                int size = data.readInt();
                if (size > 0 && size <= 256 * 1024 && size <= data.dataAvail()) {
                    byte[] message = new byte[size];
                    data.readByteArray(message);
                    data.readStrongBinder();
                    if (expected == null) {
                        byte[] cb = AlarmSoundProtocol.field(message, 3);
                        if (cb == null || !Arrays.equals(id, AlarmSoundProtocol.field(cb, 1))) {
                            result = AlarmSoundProtocol.Result.WAIT;
                        } else {
                            byte[] success = AlarmSoundProtocol.field(cb, 3);
                            if (success != null) {
                                homeReply = AlarmSoundProtocol.field(success, 2);
                                if (homeReply != null) result = AlarmSoundProtocol.Result.UPDATE_SENT;
                            } else if (AlarmSoundProtocol.field(cb, 4) == null) {
                                result = AlarmSoundProtocol.Result.WAIT;
                            }
                        }
                    } else result = AlarmSoundProtocol.response(message, id, expected);
                }
            } catch (RuntimeException malformed) {
                // Unexpected IO SDK response. Never print the response or report success.
            }
            reply.writeNoException();
            reply.writeInt(AlarmSoundProtocol.ACK.length);
            reply.writeByteArray(AlarmSoundProtocol.ACK);
            if (result != AlarmSoundProtocol.Result.WAIT) {
                update = result == AlarmSoundProtocol.Result.UPDATE_SENT;
                done.countDown();
            }
            return true;
        }
    }

    private static boolean send(IBinder service, byte[] message, Callback callback) throws RemoteException {
        Parcel request = Parcel.obtain(), reply = Parcel.obtain();
        try {
            request.writeInt(message.length);
            request.writeByteArray(message);
            request.writeStrongBinder(callback);
            if (!service.transact(SEND, request, reply, 0)) return false;
            reply.readException();
            if (reply.readInt() != AlarmSoundProtocol.ACK.length) return false;
            byte[] ack = new byte[AlarmSoundProtocol.ACK.length];
            reply.readByteArray(ack);
            return Arrays.equals(ack, AlarmSoundProtocol.ACK);
        } finally {
            request.recycle();
            reply.recycle();
        }
    }

    private static byte[] readSettings() throws IOException {
        long size = SETTINGS.length();
        if (size <= 0 || size > 65536) throw new IOException();
        byte[] bytes = new byte[(int)size];
        try (FileInputStream in = new FileInputStream(SETTINGS)) {
            int p = 0;
            while (p < size) {
                int n = in.read(bytes, p, bytes.length - p);
                if (n <= 0) throw new IOException();
                p += n;
            }
            if (in.read() != -1) throw new IOException();
        }
        return bytes;
    }

    // Keep only text from the matched smart-home response. Never forward a
    // raw response, serialized callback, link, diagnostic or account metadata.
    private static String homeQuery(IBinder service, String phrase) throws Exception {
        return homeQuery(service,phrase,false);
    }

    private static String homeQuery(IBinder service, String phrase, boolean singleReading) throws Exception {
        Callback cb = new Callback(null);
        if (!send(service, AlarmSoundProtocol.encode(phrase, cb.id, false), cb)) return "";
        boolean done = cb.done.await(3500, TimeUnit.MILLISECONDS);
        if (!send(service, new byte[]{42, 0}, cb) || !done || !cb.update || cb.homeReply == null) return "";
        JSONObject response = new JSONObject(new String(cb.homeReply, StandardCharsets.UTF_8)).optJSONObject("response");
        if (response == null) return "";
        JSONArray dirs = response.optJSONArray("directives");
        for (int i=0; dirs!=null && i<dirs.length(); i++) {
            JSONObject dir = dirs.optJSONObject(i);
            if (dir != null && "open_search".equals(dir.optString("name"))) return "";
        }
        JSONArray cards = response.optJSONArray("cards");
        if (cards == null) return "";
        String reading = "";
        for (int i=0; i<cards.length(); i++) {
            JSONObject card = cards.optJSONObject(i);
            if (card == null) continue;
            String value = card.optString("text","").trim();
            if (value.isEmpty()) continue;
            if (singleReading) {
                if (!reading.isEmpty() || value.length()>128) return "";
                reading = value;
            } else if (value.length()<=3000) return value;
        }
        return reading;
    }

    private static int home(IBinder service, String argument) throws Exception {
        JSONObject request = new JSONObject(argument);
        String kind = request.optString("kind");
        JSONObject data = new JSONObject();
        if ("list".equals(kind)) {
            long started = android.os.SystemClock.elapsedRealtime();
            data.put("lights", homeQuery(service, "Включён ли свет?"));
            data.put("climate", homeQuery(service, "Включён ли кондиционер?"));
            if (android.os.SystemClock.elapsedRealtime()-started < 5200)
                data.put("sockets", homeQuery(service, "Включены ли розетки?"));
            if (android.os.SystemClock.elapsedRealtime()-started < 5200)
                data.put("purifier", homeQuery(service, "Включён ли очиститель воздуха?"));
        } else {
            String name = request.optString("target","").trim();
            if (!AlarmSoundProtocol.homeTarget(name)) return INVALID;
            String check = "Включён ли " + name + "?";
            if ("read".equals(kind)) {
                data.put("state", homeQuery(service,check));
            } else if ("brightness".equals(kind) || "temperature".equals(kind)) {
                String question = AlarmSoundProtocol.parameterQuestion(kind, name);
                if (question == null) return INVALID;
                Double n = AlarmSoundProtocol.parameterValue(kind, homeQuery(service,question,true));
                if (n == null) return UNCONFIRMED;
                data.put("parameter", n);
            } else if ("on".equals(kind) || "off".equals(kind)) {
                homeQuery(service, ("on".equals(kind) ? "Включи " : "Выключи ") + name);
                // Even a positive conversational answer is not proof of success.
                Thread.sleep(220);
                data.put("state", homeQuery(service,check));
            } else return INVALID;
        }
        System.out.println("HOME_RESULT=" + data);
        return 0;
    }

    private static int run(String[] args) throws Exception {
        if (args.length != 2) return INVALID;
        String phrase = AlarmSoundProtocol.phrase(args[0], args[1]);
        boolean stop = args[0].equals("stop") && args[1].isEmpty();
        boolean house = args[0].equals("home");
        if (!stop && !house && phrase == null) return INVALID;
        Looper.prepareMainLooper();
        Class<?> thread = Class.forName("android.app.ActivityThread");
        Context context = (Context)thread.getMethod("getSystemContext").invoke(thread.getMethod("systemMain").invoke(null));
        if (context.checkSelfPermission("com.yandex.tv.alice.BIND_IOSDK_ALICE_SERVICE") != 0) return UNAVAILABLE;
        Intent intent = new Intent("ru.yandex.quasar.io.sdk.START_ALICE_SERVICE").setPackage("com.yandex.io.sdk");
        IBinder service = new AlarmSound().peekService(context, intent);
        if (service == null || !DESCRIPTOR.equals(service.getInterfaceDescriptor())) return UNAVAILABLE;
        if (house) return home(service, args[1]);
        if (stop) {
            Callback callback = new Callback("");
            // ACK only acknowledges transport. The daemon verifies audio actually stops.
            return send(service, AlarmSoundProtocol.stopPlayer(callback.id), callback) ? 0 : UNCONFIRMED;
        }
        long modified = SETTINGS.lastModified();
        byte[] before = readSettings();
        boolean reset = args[0].equals("reset");
        if (!AlarmSoundProtocol.matches(before, true) && !AlarmSoundProtocol.matches(before, false)) return UNAVAILABLE;
        boolean volume = args[0].equals("volume");
        boolean schedule = AlarmSoundProtocol.schedule(args[0]);
        String directive = schedule ? (args[0].equals("disable") ? AlarmSoundProtocol.CANCEL : AlarmSoundProtocol.ADD)
                                    : (volume ? AlarmSoundProtocol.LEVEL : AlarmSoundProtocol.UPDATE);
        Callback callback = new Callback(directive);
        if (!send(service, AlarmSoundProtocol.encode(phrase, callback.id), callback)) return UNCONFIRMED;
        // The native service can schedule TTS even for isSilent. End just the
        // conversation as soon as our callback completes. This is not StopAlarm.
        boolean done = callback.done.await(6, TimeUnit.SECONDS);
        if (!send(service, new byte[]{42, 0}, callback) || !done || !callback.update) return UNCONFIRMED;
        if (schedule) return 0; // Daemon independently checks every specified time in AlarmStorage.
        // The cloud response can precede the local commit. Never modify the SDK's files.
        for (int i = 0; i < 30; i++) {
            try {
                byte[] after = readSettings();
                if (volume) {
                    if (AlarmSoundProtocol.volumeMatches(after, Integer.parseInt(args[1]))) return 0;
                } else if (AlarmSoundProtocol.matches(after, reset) &&
                    (reset || !Arrays.equals(before, after) || SETTINGS.lastModified() != modified)) return 0;
            } catch (IOException | IllegalArgumentException pending) {
                // A write may still be in progress.
            }
            Thread.sleep(50);
        }
        return UNCONFIRMED;
    }

    public static void main(String[] args) {
        int status = UNCONFIRMED;
        try {
            status = run(args);
        } catch (Exception ignored) {
            // No vendor responses, user requests or account details in logs.
        }
        if (status == 0 && !args[0].equals("home")) System.out.println("ALARM_SOUND_CONFIRMED");
        System.exit(status);
    }
}
