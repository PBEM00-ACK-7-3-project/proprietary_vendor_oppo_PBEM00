// SPDX-License-Identifier: Apache-2.0
package org.pbem00.sensorlab;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.Writer;
import java.nio.charset.StandardCharsets;

/** One profile, with disjoint storage and export domains for the two event sources. */
final class Records {
    private static final String ANDROID = "android_sensor_manager", OLD = "independent_AIDL_V3_FMQ";
    final int profile;
    final boolean framework;
    final long timeMs;
    final Lab.Reading[] data;
    boolean incomplete;

    Records(int profile, boolean framework, long timeMs) {
        this.profile = profile;
        this.framework = framework;
        this.timeMs = timeMs;
        int[] types = Lab.TYPES[profile];
        data = new Lab.Reading[types.length];
        for (int i = 0; i < data.length; i++) data[i] = new Lab.Reading(types[i], framework);
    }

    static File file(File dir, int profile, boolean framework) {
        return new File(dir, (framework ? "framework-" : "profile-") + profile + ".csv");
    }

    Lab.Reading find(int type) {
        for (Lab.Reading r : data) if (r.h == type) return r;
        throw new IllegalArgumentException("unexpected type");
    }

    int period(int type) { return type == 17 ? 0 : Lab.PERIOD_US; }
    int latency() { return profile == Lab.BATCH ? Lab.BATCH_US : 0; }
    String missingSample() {
        for (Lab.Reading r : data) {
            // Significant motion is optional; a flat phone may never enter a quadrant.
            if (r.count == 0 && r.h != 17 && r.h != 27) return Lab.name(r.h);
        }
        return "";
    }

    // The writer, flush accounting and run state belong to the sensor looper.
    // It serializes the callback's floats before Android can reuse the event.
    static final class Capture {
        private final Records records;
        private final BufferedWriter out;
        private final StringBuilder row = new StringBuilder(192);
        private final char[] chars = new char[192];

        Capture(Records records, Writer writer, long now, int bootCount) throws IOException {
            if (!records.framework) throw new IllegalArgumentException("read-only archive");
            this.records = records;
            out = new BufferedWriter(writer, 16384);
            out.write("# profile=" + (char)('A' + records.profile) + ",time_ms=" + records.timeMs
                    + ",source=" + ANDROID + ",protocol=" + Lab.PROTOCOL + ",boot_count=" + bootCount + "\n");
            out.write(now + ",READY," + records.data.length + ",0," + Lab.PROTOCOL + "\n");
        }
        private void control(Lab.Reading r, long now, String line) throws IOException {
            r.update(line.split(","), now);
            out.write(now + "," + line + "\n");
        }
        void info(long now, int type, float max, float resolution, int mode, int fifo, boolean wake) throws IOException {
            control(records.find(type), now, "INFO," + type + "," + max + "," + resolution + "," + mode
                    + "," + records.period(type) + "," + records.latency() + "," + fifo + "," + (wake ? 1 : 0));
        }
        void event(long now, int type, long eventNs, int accuracy, float[] values) throws IOException {
            Lab.Reading r = records.find(type);
            // A flush marker delimits this stream, even while others are still draining.
            if (r.flushes != 0 || r.stopped || (type == 17 && r.count != 0)) return;
            r.event(eventNs, now, accuracy, values);
            row.setLength(0);
            row.append(now).append(",E,").append(type).append(',').append(eventNs).append(',').append(accuracy);
            for (float value : values) row.append(',').append(value);
            row.append('\n');
            row.getChars(0, row.length(), chars, 0);
            out.write(chars, 0, row.length());
        }
        void mark(long now, long tap, boolean first) throws IOException {
            control(records.find(19), now, "M,0," + tap + (first ? ",walk_start" : ",walk_stop"));
        }
        boolean flushed(long now, int type) throws IOException {
            Lab.Reading r = records.find(type);
            if (type != 17 && r.flushes == 0) control(r, now, "F," + type + ",framework");
            for (Lab.Reading stream : records.data) if (stream.h != 17 && stream.flushes == 0) return false;
            return true;
        }
        void finish(long now) throws IOException {
            if (!records.missingSample().isEmpty()) throw new IOException("missing samples");
            for (Lab.Reading r : records.data)
                if (!r.active || r.flushes != (r.h == 17 ? 0 : 1)) throw new IOException("incomplete flush");
            for (Lab.Reading r : records.data)
                control(r, now, "STOP," + r.h + "," + r.count + "," + r.flushes);
            out.write(now + ",END,1\n");
            out.flush();
        }
    }

    static Records load(File dir, int profile, boolean framework) throws IOException {
        try (BufferedReader in = new BufferedReader(new InputStreamReader(
                new FileInputStream(file(dir, profile, framework)), StandardCharsets.UTF_8))) {
            Records result = read(in, profile, framework);
            if (in.readLine() != null) throw new IOException("trailing rows");
            return result;
        }
    }
    // Stream one section at a time. A broken or unknown file is still exportable verbatim.
    static Records read(BufferedReader in, int profile, boolean framework) throws IOException {
        String line;
        do {
            line = in.readLine();
            if (line == null) throw new IOException("missing profile");
        } while (line.startsWith("#") && !line.startsWith("# profile="));
        String[] header = line.split(",");
        if (!header[0].equals("# profile=" + (char)('A' + profile))) throw new IOException("wrong profile");
        long time = 0;
        int protocol = 0;
        String source = "";
        for (String field : header) {
            if (field.startsWith("time_ms=")) time = Long.parseLong(field.substring(8));
            if (field.startsWith("protocol=")) protocol = Integer.parseInt(field.substring(9));
            if (field.startsWith("source=")) source = field.substring(7);
        }
        if (!source.equals(framework ? ANDROID : OLD) || (framework ? protocol != Lab.PROTOCOL : protocol > 6))
            throw new IOException("source or version");
        Records result = new Records(profile, framework, time);
        boolean ready = false;
        while ((line = in.readLine()) != null) {
            int comma = line.indexOf(',');
            if (comma <= 0) throw new IOException("bad row");
            long now = Long.parseLong(line.substring(0, comma));
            String[] a = line.substring(comma + 1).split(",", -1);
            int type = Integer.parseInt(a[1]);
            if (!ready) {
                if (!a[0].equals("READY") || (framework && (a.length != 4 || type != result.data.length
                        || !a[2].equals("0") || Integer.parseInt(a[3]) != protocol))) throw new IOException("bad READY");
                ready = true;
                continue;
            }
            if (a[0].equals("END")) {
                result.incomplete = type != 1 || (framework && !result.missingSample().isEmpty());
                for (Lab.Reading r : result.data) {
                    if (!r.stopped || !r.error.isEmpty()) result.incomplete = true;
                    r.stopped = true;
                }
                return result;
            }
            // Old detector rows stay in the original file, not in the current UI or counter.
            if (!framework && (type == 18 || a[0].equals("T"))) continue;
            Lab.Reading r = result.find(a[0].equals("M") ? 19 : type);
            if (framework) {
                boolean valid;
                switch (a[0]) {
                    case "INFO": valid = !r.active && a.length == 9; break;
                    case "E": valid = r.active && r.flushes == 0 && (type != 17 || r.count == 0); break;
                    case "M": valid = type == 0 && r.active; break;
                    case "F": valid = type != 17 && r.active && r.flushes == 0 && a[2].equals("framework"); break;
                    case "STOP": valid = r.active && r.flushes == (type == 17 ? 0 : 1); break;
                    default: valid = false; // No raw DSP, FMQ or hardware-source diagnostics in v7.
                }
                if (!valid || r.stopped) throw new IOException("bad framework row");
            }
            r.update(a, now);
        }
        throw new IOException("truncated profile");
    }

    static void export(File dir, boolean framework, OutputStream out) throws IOException {
        String guide = framework ?
                "# R17 Android SensorManager v7; callback_boottime_ns,kind,android_type,... (not HAL handles)\n" +
                "# READY: profile_type_count,0(no deadline),protocol; INFO: max,resolution,reporting_mode,requested_period_us,requested_latency_us,fifo_max,wakeup\n" +
                "# E: event_ns,SensorEvent.accuracy,values; 17=one-shot TriggerEvent with accuracy=-1; F: framework (onFlushCompleted only)\n" +
                "# Trigger callbacks arrive on main; callback times can interleave across types. Batch settings are requests, not guarantees.\n" :
                "# R17 independent FMQ archive; receive_boottime_ns,kind,handle,...; READY: handle_count,seconds_left[,protocol]\n" +
                "# INFO: max,res,flags,latency_ns; E: event_ns,accuracy(-1=NA),values; R: observed_ns,ssc_code; F: local|dsp; T: heartbeat\n" +
                "# S: backend_boottime_ns,event_ns(0=bad_clock),msg_id,ticks,mapped,payload_bytes,f1,f2,f3 (-=unavailable)\n" +
                "# S v4+ vectors: X,Y,Z,W(- for 3 axes),DSP status; S light: uncapped lux,data1,status; proximity 769: FAR=0/NEAR=1,raw_adc,status\n" +
                "# SRC,19: step_counter or pedometer; S,19 step_counter 1025: raw_float_count,-,status; S pedometer: 775 baseline,1028 update\n" +
                "# S mapped does not imply FMQ delivery; K: cal_ticks,status,biasX,biasY,biasZ; H,19: independent reference\n";
        out.write((guide + "# STOP: sample_count,flush_count; END: success; M,0: user_mark_boottime_ns,walk_start|walk_stop\n" +
                "# E,19: first count is a baseline; boot_count at capture (-1=unknown); profiles can span boots\n").getBytes(StandardCharsets.UTF_8));
        byte[] buffer = new byte[16384];
        for (int profile = 0; profile < Lab.TYPES.length; ++profile) {
            File f = file(dir, profile, framework);
            if (!f.isFile()) continue;
            try (FileInputStream in = new FileInputStream(f)) {
                int n;
                while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
            }
        }
        out.flush();
    }
}
