// SPDX-License-Identifier: Apache-2.0
package org.pbem00.sensorlab;

import android.content.Context;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener2;
import android.hardware.SensorManager;
import android.hardware.TriggerEvent;
import android.hardware.TriggerEventListener;
import android.os.Handler;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.AtomicFile;

import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/** One user-initiated run. Registration, events, persistence and teardown share a looper. */
final class Bridge implements SensorEventListener2 {
    private static final String CANCELLED = "本轮已取消";
    private static final int FLUSH_TIMEOUT_MS = 2500;
    // A recreated Activity can appear before the previous worker has finished
    // unregistering. AtomicFile does not serialize writers to the same path.
    private static final AtomicBoolean ACTIVE = new AtomicBoolean();
    private boolean ownsRun;
    private final Handler worker;
    private final SensorManager manager;
    private final Runnable done;
    final Records records;
    private AtomicFile file;
    private FileOutputStream stream;
    private Records.Capture capture;
    private Sensor motion;
    private boolean closed, draining, registered;
    // Cancellation is visible even when registration is still in a system call.
    private volatile boolean cancelled, stopping;
    boolean saved;
    String issue;

    Bridge(Handler worker, SensorManager manager, int profile, Runnable done) {
        this.worker = worker;
        this.manager = manager;
        this.done = done;
        records = new Records(profile, true, System.currentTimeMillis());
    }

    void start(Context context, Runnable ready) {
        if (closed) return;
        if (cancelled) { finish(CANCELLED); return; }
        ownsRun = ACTIVE.compareAndSet(false, true);
        if (!ownsRun) { finish("另一轮测试尚未结束，请稍后重试"); return; }
        try {
            Sensor[] sensors = new Sensor[records.data.length];
            for (int i = 0; i < sensors.length; i++) {
                int type = records.data[i].h;
                Sensor sensor = manager.getDefaultSensor(type);
                if (sensor == null) {
                    finish("系统未提供" + Lab.name(type) + "（类型 " + type + "），请检查传感器服务");
                    return;
                }
                if ((type == Sensor.TYPE_SIGNIFICANT_MOTION) != (sensor.getReportingMode() == Sensor.REPORTING_MODE_ONE_SHOT)) {
                    finish(Lab.name(type) + "上报模式不符");
                    return;
                }
                sensors[i] = sensor;
            }
            int boot = -1;
            try { boot = Settings.Global.getInt(context.getContentResolver(), Settings.Global.BOOT_COUNT, -1); }
            catch (SecurityException ignored) { /* Optional metadata, not a reason to request permission. */ }
            file = new AtomicFile(Records.file(context.getFilesDir(), records.profile, true));
            stream = file.startWrite();
            capture = new Records.Capture(records, new OutputStreamWriter(stream, StandardCharsets.UTF_8), now(), boot);
            for (Sensor sensor : sensors) {
                if (cancelled) { finish(CANCELLED); return; }
                int type = sensor.getType();
                boolean ok;
                if (type == Sensor.TYPE_SIGNIFICANT_MOTION) {
                    motion = sensor;
                    ok = manager.requestTriggerSensor(trigger, sensor);
                } else {
                    registered = true;
                    ok = manager.registerListener(this, sensor, records.period(type), records.latency(), worker);
                }
                if (!ok) { finish(Lab.name(type) + "注册失败，请检查系统传感器服务或权限"); return; }
                capture.info(now(), type, sensor.getMaximumRange(), sensor.getResolution(), sensor.getReportingMode(),
                        sensor.getFifoMaxEventCount(), sensor.isWakeUpSensor());
            }
            if (cancelled) finish(CANCELLED);
            else ready.run();
        } catch (SecurityException denied) {
            finish(records.profile == Lab.WALK ? "计步器需要身体活动权限" : "系统拒绝访问传感器");
        } catch (IOException e) {
            finish("无法写入记录，请检查可用空间");
        } catch (RuntimeException e) {
            finish("系统传感器服务不可用，请检查服务和 Registry");
        }
    }

    private static long now() { return SystemClock.elapsedRealtimeNanos(); }

    @Override public void onSensorChanged(SensorEvent event) {
        sample(now(), event.sensor.getType(), event.timestamp, event.accuracy, event.values);
    }
    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) { /* Stored per event. */ }

    // TriggerEventListener runs on main and Android disarms it before onTrigger.
    // Take the timestamp here, copy the one-shot payload, and never rearm this run.
    private final TriggerEventListener trigger = new TriggerEventListener() {
        @Override public void onTrigger(TriggerEvent event) {
            long received = now();
            if (stopping) return;
            long time = event.timestamp;
            float[] values = event.values.clone();
            worker.post(() -> {
                motion = null;
                sample(received, Sensor.TYPE_SIGNIFICANT_MOTION, time, -1, values);
            });
        }
    };
    private void sample(long received, int type, long timestamp, int accuracy, float[] values) {
        if (closed || cancelled) return;
        try {
            capture.event(received, type, timestamp, accuracy, values);
        } catch (IOException e) {
            finish("写入失败，请检查可用空间");
        } catch (RuntimeException e) {
            finish(Lab.name(type) + "事件时间或格式异常");
        }
    }
    void mark(boolean first) {
        long tap = now();
        worker.post(() -> {
            if (closed || cancelled) return;
            try { capture.mark(now(), tap, first); }
            catch (IOException | RuntimeException e) { finish("无法记录起止标记"); }
        });
    }
    void cancel() {
        stopping = cancelled = true;
        worker.post(() -> finish(CANCELLED));
    }
    void stop() {
        stopping = true;
        worker.post(() -> {
            if (closed || draining || cancelled) return;
            draining = true;
            try {
                disarm();
                // Only the regular streams share this listener, never a one-shot sensor.
                if (!manager.flush(this)) { finish("系统拒绝排空请求"); return; }
                worker.postDelayed(timeout, FLUSH_TIMEOUT_MS);
            } catch (RuntimeException e) { finish("系统排空请求失败"); }
        });
    }
    private final Runnable timeout = () -> finish("等待系统排空超时");
    @Override public void onFlushCompleted(Sensor sensor) {
        if (!draining || closed || cancelled) return;
        try {
            if (capture.flushed(now(), sensor.getType())) {
                String missing = records.missingSample();
                finish(missing.isEmpty() ? "" : missing + "没有事件，请检查系统传感器服务或稍后重试");
            }
        } catch (IOException | RuntimeException e) { finish("无法记录排空结果"); }
    }
    private void disarm() {
        if (motion == null) return;
        manager.cancelTriggerSensor(trigger, motion); // Already fired is also a valid outcome.
        motion = null;
    }
    private void finish(String problem) {
        if (closed) return;
        closed = stopping = true;
        worker.removeCallbacks(timeout);
        try { disarm(); }
        catch (RuntimeException e) { problem = "显著运动注销失败"; }
        try { if (registered) manager.unregisterListener(this); }
        catch (RuntimeException e) { problem = "传感器注销失败"; }
        issue = cancelled ? CANCELLED : problem;
        try {
            if (issue.isEmpty()) {
                capture.finish(now());
                file.finishWrite(stream);
                saved = true;
            }
        } catch (IOException | RuntimeException e) {
            issue = "无法保存记录，请检查可用空间";
        } finally {
            try { if (!saved && stream != null) file.failWrite(stream); }
            catch (RuntimeException e) { issue = "临时记录清理失败"; }
            if (ownsRun) ACTIVE.set(false);
            done.run();
        }
    }
}
