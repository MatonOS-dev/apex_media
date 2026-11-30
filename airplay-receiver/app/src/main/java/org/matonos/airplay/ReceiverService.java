package org.matonos.airplay;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.IBinder;
import android.provider.Settings;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayDeque;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.TimeUnit;

public final class ReceiverService extends Service {
    static final String TAG = "MatonAirPlay";
    private static final String PREFS = "receiver";
    private static final String CHANNEL_ID = "airplay_receiver";
    private static final int NOTIFICATION_ID = 17;
    private static final AtomicInteger PROCESS_INSTANCE_IDS = new AtomicInteger();
    private static final int PORT = 5000;
    private static final long IDLE_MS = 2000;
    private final ScheduledExecutorService executor = Executors.newScheduledThreadPool(3);
    private final Object audioLock = new Object();
    private volatile boolean stopping;
    private volatile long lastAudioAt;
    private volatile boolean playing;
    private volatile boolean audioFlow;
    private WifiManager.MulticastLock multicastLock;
    private NsdManager nsdManager;
    private NsdManager.RegistrationListener registrationListener;
    private AudioManager audioManager;
    private AudioFocusRequest focusRequest;
    private AudioTrack audioTrack;
    private volatile boolean hasAudioFocus;
    private volatile Process shairportProcess;
    private String deviceName;
    private String serviceName;

    static boolean isEnabled(Context context) {
        return context.getSharedPreferences(PREFS, MODE_PRIVATE).getBoolean("enabled", false);
    }

    static void setEnabled(Context context, boolean enabled) {
        if (!context.getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean("enabled", enabled).commit()) {
            throw new IllegalStateException("Could not persist AirPlay receiver enabled state");
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        createNotificationChannel();
        deviceName = getDeviceName();
        serviceName = getServiceName(deviceName, getAirplayDeviceId());
        try {
            WifiManager wifi = getSystemService(WifiManager.class);
            multicastLock = wifi.createMulticastLock("MatonAirPlayReceiver");
            multicastLock.setReferenceCounted(false);
            multicastLock.acquire();
        } catch (RuntimeException e) {
            Log.e(TAG, "Could not acquire multicast lock for AirPlay receiver", e);
            stopSelf();
            return;
        }
        audioManager = getSystemService(AudioManager.class);
        startForeground(NOTIFICATION_ID, buildNotification(false));
        registerNsd();
        executor.execute(this::runReceiverLoop);
        executor.scheduleAtFixedRate(this::checkIdleAudio, 500, 500, TimeUnit.MILLISECONDS);
    }

    private void createNotificationChannel() {
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL_ID,
                "AirPlay receiver", NotificationManager.IMPORTANCE_LOW));
    }

    private Notification buildNotification(boolean isPlaying) {
        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle(isPlaying ? "Playing from AirPlay" : "AirPlay receiver on · " + deviceName)
                .setContentText(isPlaying ? deviceName : "Ready to receive audio")
                .setOngoing(true)
                .build();
    }

    private String getDeviceName() {
        String name = Settings.Global.getString(getContentResolver(), Settings.Global.DEVICE_NAME);
        if (name == null || name.trim().isEmpty()) name = Build.MODEL;
        if (name == null || name.trim().isEmpty()) throw new IllegalStateException("Device name is empty");
        return name.trim();
    }

    private byte[] getAirplayDeviceId() {
        synchronized (getSharedPreferences(PREFS, MODE_PRIVATE)) {
            String stored = getSharedPreferences(PREFS, MODE_PRIVATE).getString("device_id", null);
            if (stored != null) {
                try {
                    byte[] bytes = new byte[6];
                    if (stored.length() != 12) throw new IllegalArgumentException("stored id length");
                    for (int i = 0; i < bytes.length; i++) bytes[i] = (byte) Integer.parseInt(stored.substring(i * 2, i * 2 + 2), 16);
                    return bytes;
                } catch (RuntimeException e) {
                    Log.e(TAG, "Stored AirPlay hardware address is malformed; generating a replacement", e);
                }
            }
            byte[] bytes = new byte[6];
            new SecureRandom().nextBytes(bytes);
            bytes[0] = (byte) ((bytes[0] & 0xfc) | 0x02); // locally administered unicast address
            StringBuilder hex = new StringBuilder(12);
            for (byte value : bytes) hex.append(String.format(Locale.ROOT, "%02X", value & 0xff));
            if (!getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString("device_id", hex.toString()).commit()) {
                throw new IllegalStateException("Could not persist generated AirPlay hardware address");
            }
            return bytes;
        }
    }

    private String getServiceName(String name, byte[] deviceId) {
        try {
            MessageDigest digest = MessageDigest.getInstance("MD5");
            digest.update(name.getBytes(StandardCharsets.UTF_8));
            digest.update(deviceId);
            digest.update(new byte[2]); // Shairport hashes its 8-byte storage field, zero-padded after the MAC.
            byte[] hash = digest.digest();
            StringBuilder result = new StringBuilder(13 + name.length());
            for (int i = 0; i < 6; i++) result.append(String.format(Locale.ROOT, "%02X", hash[i] & 0xff));
            result.append('@').append(name);
            return result.toString();
        } catch (Exception e) {
            Log.e(TAG, "Could not derive AirPlay 1 service name", e);
            throw new IllegalStateException("Could not derive AirPlay 1 service name", e);
        }
    }

    private void registerNsd() {
        nsdManager = getSystemService(NsdManager.class);
        NsdServiceInfo info = new NsdServiceInfo();
        info.setServiceName(serviceName);
        info.setServiceType("_raop._tcp.");
        info.setPort(PORT);
        String[][] records = {
                {"sf", "0x4"}, {"fv", "76400.10"}, {"am", "ShairportSync"},
                {"vs", "105.1"}, {"tp", "TCP,UDP"}, {"vn", "65537"},
                {"ss", "16"}, {"sr", "44100"}, {"da", "true"}, {"sv", "false"},
                {"et", "0,1"}, {"ek", "1"}, {"cn", "0,1"}, {"ch", "2"},
                {"txtvers", "1"}, {"pw", "false"}
        };
        for (String[] record : records) {
            try {
                info.setAttribute(record[0], record[1]);
            } catch (IllegalArgumentException e) {
                Log.e(TAG, "Could not set AirPlay mDNS TXT record " + record[0] + "=" + record[1], e);
                throw e;
            }
        }
        registrationListener = new NsdManager.RegistrationListener() {
            @Override public void onRegistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {
                Log.e(TAG, "AirPlay NSD registration failed name=" + serviceName + " error=" + errorCode);
            }
            @Override public void onUnregistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {
                Log.e(TAG, "AirPlay NSD unregistration failed name=" + serviceName + " error=" + errorCode);
            }
            @Override public void onServiceRegistered(NsdServiceInfo serviceInfo) {
                Log.i(TAG, "AirPlay NSD registered name=" + serviceInfo.getServiceName() + " port=" + PORT);
            }
            @Override public void onServiceUnregistered(NsdServiceInfo serviceInfo) {
                Log.i(TAG, "AirPlay NSD unregistered name=" + serviceInfo.getServiceName());
            }
        };
        nsdManager.registerService(info, NsdManager.PROTOCOL_DNS_SD, registrationListener);
    }

    private void runReceiverLoop() {
        while (!stopping) {
            Process process = null;
            ArrayDeque<String> stderrTail = new ArrayDeque<>();
            try {
                File config = writeConfig();
                File binary = new File(getApplicationInfo().nativeLibraryDir, "libshairport.so");
                if (!binary.canExecute()) throw new IOException("Shairport executable is missing or not executable: " + binary);
                ProcessBuilder builder = new ProcessBuilder(binary.getAbsolutePath(), "-c", config.getAbsolutePath());
                builder.environment().put("LD_LIBRARY_PATH", getApplicationInfo().nativeLibraryDir);
                process = builder.start();
                shairportProcess = process;
                int processInstance = PROCESS_INSTANCE_IDS.incrementAndGet();
                final Process running = process;
                executor.execute(() -> readStderr(running, stderrTail, processInstance));
                Log.i(TAG, "Started Shairport Sync instance=" + processInstance + " config=" + config.getAbsolutePath());
                readAudio(process.getInputStream());
                int exitCode = process.waitFor();
                String stderrSummary;
                synchronized (stderrTail) { stderrSummary = String.join(" | ", stderrTail); }
                if (!stopping) Log.e(TAG, "Shairport Sync exited unexpectedly exit=" + exitCode + " instance=" + processInstance + " stderr=" + stderrSummary);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                if (!stopping) Log.e(TAG, "Shairport receiver loop interrupted unexpectedly", e);
                return;
            } catch (Exception e) {
                if (!stopping) Log.e(TAG, "Shairport Sync startup or audio stream failed", e);
                if (process != null) process.destroyForcibly();
            } finally {
                shairportProcess = null;
            }
            if (!stopping) {
                try { Thread.sleep(5000); }
                catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    if (!stopping) Log.e(TAG, "Interrupted while waiting to restart Shairport Sync", e);
                    return;
                }
            }
        }
    }

    private File writeConfig() throws IOException {
        String id = getSharedPreferences(PREFS, MODE_PRIVATE).getString("device_id", null);
        if (id == null || id.length() != 12) throw new IOException("Persisted AirPlay hardware address is unavailable");
        File file = new File(getFilesDir(), "shairport-sync.conf");
        String escapedName = deviceName.replace("\\", "\\\\").replace("\"", "\\\"");
        String content = "general = {\n" +
                "  name = \"" + escapedName + "\";\n" +
                "  hw_addr = \"" + id + "\";\n" +
                "  mdns_backend = \"none\";\n" +
                "  output_backend = \"stdout\";\n" +
                "  port = " + PORT + ";\n" +
                "  output_format = \"S16\";\n" +
                "  output_rate = 44100;\n" +
                "  output_channels = 2;\n" +
                "};\n";
        try (FileOutputStream output = new FileOutputStream(file, false)) {
            output.write(content.getBytes(StandardCharsets.UTF_8));
            output.getFD().sync();
        }
        return file;
    }

    private void readStderr(Process process, ArrayDeque<String> tail, int processInstance) {
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getErrorStream(), StandardCharsets.UTF_8))) {
            String line;
            while ((line = reader.readLine()) != null) {
                Log.i(TAG, "shairport[instance=" + processInstance + "]: " + line);
                synchronized (tail) {
                    if (tail.size() == 40) tail.removeFirst();
                    tail.addLast(line);
                }
            }
        } catch (IOException e) {
            if (!stopping) Log.e(TAG, "Could not read Shairport stderr instance=" + processInstance, e);
        }
    }

    private void readAudio(InputStream stream) throws IOException {
        try (BufferedInputStream input = new BufferedInputStream(stream)) {
            byte[] buffer = new byte[16387];
            int carry = 0;
            int count;
            while (!stopping && (count = input.read(buffer, carry, buffer.length - carry)) != -1) {
                int total = carry + count;
                int aligned = total & ~3; // S16 stereo PCM is four bytes per frame.
                if (aligned == 0) {
                    carry = total;
                    continue;
                }
                lastAudioAt = System.currentTimeMillis();
                audioFlow = true;
                ensureAudioFocusAndTrack();
                synchronized (audioLock) {
                    if (hasAudioFocus && audioTrack != null && audioTrack.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) {
                        int offset = 0;
                        while (offset < aligned && !stopping && hasAudioFocus) {
                            int written = audioTrack.write(buffer, offset, aligned - offset, AudioTrack.WRITE_BLOCKING);
                            if (written < 0) {
                                Log.e(TAG, "AudioTrack.write failed code=" + written + " offset=" + offset + " bytes=" + aligned);
                                throw new IOException("AudioTrack.write returned " + written);
                            }
                            if (written == 0) throw new IOException("AudioTrack.write returned zero for non-empty audio");
                            if ((written & 3) != 0) {
                                Log.e(TAG, "AudioTrack.write returned a partial PCM frame bytes=" + written);
                                throw new IOException("AudioTrack.write returned a non-frame-aligned byte count");
                            }
                            offset += written;
                        }
                    }
                }
                carry = total - aligned;
                if (carry > 0) System.arraycopy(buffer, aligned, buffer, 0, carry);
            }
            if (carry != 0 && !stopping) {
                Log.e(TAG, "Shairport stdout ended with a partial S16 stereo frame bytes=" + carry);
                throw new IOException("Shairport stdout ended mid-frame");
            }
        }
    }

    private void ensureAudioFocusAndTrack() throws IOException {
        synchronized (audioLock) {
            if (!hasAudioFocus && focusRequest == null) requestFocus();
            if (hasAudioFocus && audioTrack == null) {
                int minimum = AudioTrack.getMinBufferSize(44100, android.media.AudioFormat.CHANNEL_OUT_STEREO,
                        android.media.AudioFormat.ENCODING_PCM_16BIT);
                if (minimum <= 0) throw new IOException("AudioTrack minimum buffer query failed code=" + minimum);
                audioTrack = new AudioTrack.Builder()
                        .setAudioAttributes(new AudioAttributes.Builder()
                                .setUsage(AudioAttributes.USAGE_MEDIA)
                                .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                        .setAudioFormat(new android.media.AudioFormat.Builder()
                                .setSampleRate(44100)
                                .setEncoding(android.media.AudioFormat.ENCODING_PCM_16BIT)
                                .setChannelMask(android.media.AudioFormat.CHANNEL_OUT_STEREO).build())
                        .setBufferSizeInBytes(minimum)
                        .setTransferMode(AudioTrack.MODE_STREAM).build();
                if (audioTrack.getState() != AudioTrack.STATE_INITIALIZED) {
                    int state = audioTrack.getState();
                    audioTrack.release();
                    audioTrack = null;
                    throw new IOException("AudioTrack initialization failed state=" + state);
                }
                audioTrack.play();
                playing = true;
                getSystemService(NotificationManager.class).notify(NOTIFICATION_ID, buildNotification(true));
                Log.i(TAG, "AirPlay audio started");
            }
        }
    }

    private void requestFocus() {
        AudioManager.OnAudioFocusChangeListener listener = change -> {
            synchronized (audioLock) {
                if (change == AudioManager.AUDIOFOCUS_GAIN) {
                    hasAudioFocus = true;
                    if (audioTrack != null && audioTrack.getPlayState() == AudioTrack.PLAYSTATE_PAUSED) {
                        try { audioTrack.play(); }
                        catch (RuntimeException e) { Log.e(TAG, "Could not resume AudioTrack after focus gain", e); }
                    }
                    Log.i(TAG, "Audio focus gained");
                } else {
                    hasAudioFocus = false;
                    if (audioTrack != null && audioTrack.getPlayState() == AudioTrack.PLAYSTATE_PLAYING) {
                        try { audioTrack.pause(); audioTrack.flush(); }
                        catch (RuntimeException e) { Log.e(TAG, "Could not pause AudioTrack after focus loss", e); }
                    }
                    Log.i(TAG, "Audio focus lost change=" + change + "; incoming AirPlay audio will be dropped");
                }
            }
        };
        focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                .setOnAudioFocusChangeListener(listener).build();
        int result = audioManager.requestAudioFocus(focusRequest);
        hasAudioFocus = result == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        Log.i(TAG, "Requested audio focus result=" + result);
    }

    private void checkIdleAudio() {
        if (!audioFlow || System.currentTimeMillis() - lastAudioAt < IDLE_MS) return;
        synchronized (audioLock) {
            if (!audioFlow || System.currentTimeMillis() - lastAudioAt < IDLE_MS) return;
            audioFlow = false;
            releaseAudio();
            Log.i(TAG, "AirPlay audio idle for at least 2 seconds; released AudioTrack and focus");
        }
    }

    private void releaseAudio() {
        boolean wasPlaying = playing;
        playing = false;
        if (audioTrack != null) {
            try { audioTrack.pause(); audioTrack.flush(); audioTrack.release(); }
            catch (RuntimeException e) { Log.e(TAG, "AudioTrack shutdown failed", e); }
            audioTrack = null;
        }
        if (focusRequest != null && audioManager != null) {
            int result = audioManager.abandonAudioFocusRequest(focusRequest);
            if (result != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) Log.e(TAG, "abandonAudioFocusRequest returned " + result);
            focusRequest = null;
        }
        hasAudioFocus = false;
        if (wasPlaying) getSystemService(NotificationManager.class).notify(NOTIFICATION_ID, buildNotification(false));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (!isEnabled(this)) {
            stopSelf(startId);
            return START_NOT_STICKY;
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        stopping = true;
        executor.shutdownNow();
        Process process = shairportProcess;
        if (process != null) {
            process.destroy();
            try {
                if (!process.waitFor(2, TimeUnit.SECONDS)) process.destroyForcibly();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                Log.e(TAG, "Interrupted while stopping Shairport process", e);
                process.destroyForcibly();
            }
        }
        synchronized (audioLock) { releaseAudio(); }
        if (nsdManager != null && registrationListener != null) {
            try { nsdManager.unregisterService(registrationListener); }
            catch (RuntimeException e) { Log.e(TAG, "Could not unregister AirPlay NSD service name=" + serviceName, e); }
        }
        if (multicastLock != null && multicastLock.isHeld()) {
            try { multicastLock.release(); }
            catch (RuntimeException e) { Log.e(TAG, "Could not release AirPlay multicast lock", e); }
        }
        stopForeground(STOP_FOREGROUND_REMOVE);
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
