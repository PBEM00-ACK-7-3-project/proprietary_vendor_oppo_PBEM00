// SPDX-License-Identifier: Apache-2.0
package org.pbem00.sensorlab;

import java.util.Locale;

final class Lab {
    static final String[] TITLES = {"光感与接近", "方向与重力", "惯性与磁场", "旋转向量", "步数与运动", "批处理"};
    // Android sensor types, not SensorService handles. Type 27 (device orientation)
    // is accessible by number although its symbolic constant is not in the public SDK.
    static final int[][] TYPES = {{5, 8}, {27, 9, 10}, {1, 4, 2}, {11, 15, 20}, {19, 17}, {1, 4}};
    static final int WALK = 4, BATCH = 5, PROTOCOL = 7;
    static final int PERIOD_US = 20_000, BATCH_US = 200_000;
    private static final String STEP_COUNTER = "step_counter", PEDOMETER = "pedometer";
    private static final String[] ACCURACY = {"不可靠", "低精度", "中精度", "高精度"};
    static final String[] STEPS = {
        "先露出屏幕顶部 3 秒，再遮住 3 秒，然后移开。重复两次，核对明暗与近远顺序。",
        "先平放，再竖起手机，逆时针转向四边各停 2 秒。设备方向只显示系统最近一次上报的象限，平放时可能不更新。",
        "远离磁性支架，静放 5 秒再缓慢翻面、画 8 字。陀螺峰值按全部采样帧统计，单列不可靠帧。",
        "屏幕朝上静放 2 秒，平转 90° 再回正，最后竖起。相对转角以首秒后第一帧为起点，不是罗盘航向。地磁旋转向量保留固件原有变化，帧间角只作统计。",
        "等计步基线后点「准备起步」，安全地走 20 步，停稳后点「已走完」。静置 30 秒等延迟更新。按计数更新时间统计，显著运动每轮最多触发一次。",
        "请求 20 ms 采样、最大上报延迟 200 ms。静放 5 秒后停止。系统也可能逐帧上报，可导出对比事件与回调时间。"
    };
    static String name(int h) {
        switch (h) {
            case 1: return "加速度";
            case 2: return "磁场";
            case 4: return "陀螺仪";
            case 5: return "环境光";
            case 8: return "接近";
            case 9: return "重力";
            case 10: return "线性加速度";
            case 11: return "旋转向量";
            case 15: return "游戏旋转向量";
            case 17: return "显著运动";
            case 19: return "计步器";
            case 20: return "地磁旋转向量";
            case 27: return "设备方向";
            default: return "通路";
        }
    }
    static String unit(int h) {
        switch (h) {
            case 1: case 9: case 10: return "m/s²";
            case 2: return "µT";
            case 4: return "rad/s";
            case 5: return "lx";
            case 8: return "cm";
            case 19: return "步";
            default: return "";
        }
    }
    static String fmt(String pattern, Object... items) {
        return String.format(Locale.US, pattern, items);
    }
    static String error(String stage) {
        switch (stage) {
            case "discovery": return "未发现传感器，请检查 Registry";
            case "missing": return "未枚举";
            case "counter_source": return "未确认 LSM6DSM 硬件计步器";
            case "initialize": return "FMQ 初始化失败";
            case "activate": return "订阅失败";
            case "samples": return "未收到样本";
            case "flush_timeout": return "Flush 超时";
            case "flush_request": return "Flush 请求失败";
            case "stop": return "停流失败";
            case "event_time_or_type": return "时间戳或类型异常";
            case "range": return "超出声明量程";
            case "trace_overflow": return "DSP 诊断队列溢出，原码不完整";
            default: return stage;
        }
    }

    static int dimensions(int type) {
        switch (type) {
            case 1: case 2: case 4: case 9: case 10: return 3;
            case 11: case 20: return 5;
            case 15: return 4;
            default: return 1;
        }
    }

    // Relative angles only. q and -q describe the same attitude; the optional
    // fifth HAL component is heading accuracy, not part of the quaternion.
    static final class Rotation {
        private final double[] origin = new double[4], previous = new double[4];
        long prior, startupInterval, jumpInterval;
        double turn, tilt, startupJump, jump;
        int rawFrames, highFrames, undefined;
        boolean ready;
        private static double angle(double[] a, double[] b, double norm) {
            double dot = 0;
            for (int i = 0; i < 4; ++i) dot += a[i] * b[i];
            return Math.toDegrees(2 * Math.acos(Math.min(1, Math.abs(dot) / norm)));
        }
        void update(double[] q, double norm, long time, long first) {
            // Classify each delivered pair by its earlier event, including the pair
            // crossing 1 s in startup. Only the relative curve waits for 1 s.
            if (prior > 0) {
                double delta = angle(previous, q, norm);
                if (!ready) {
                    if (startupInterval == 0 || delta > startupJump) {
                        startupJump = delta;
                        startupInterval = time - prior;
                    }
                } else if (jumpInterval == 0 || delta > jump) {
                    jump = delta;
                    jumpInterval = time - prior;
                }
            }
            for (int i = 0; i < 4; ++i) previous[i] = q[i] / norm;
            prior = time;
            if (!ready) {
                if (time - first < 1_000_000_000L) return;
                System.arraycopy(previous, 0, origin, 0, 4);
                ready = true;
            } else {
                turn = angle(origin, q, norm);
            }
            tilt = Math.toDegrees(2 * Math.asin(Math.min(1, Math.hypot(previous[0], previous[1]))));
        }
        private static String peak(double degrees, long interval) {
            return interval == 0 ? "样本不足" : fmt("%.3f° / %.3f ms", degrees, interval / 1e6);
        }
        String jumps() {
            return "\n首秒最大帧间角 " + peak(startupJump, startupInterval)
                    + "\n首秒后最大帧间角 " + peak(jump, jumpInterval)
                    + (undefined == 0 ? "" : "\n" + undefined + " 帧未参与角度统计，保留原值");
        }
    }

    // A mark carries the tap time, not the time its row reaches the writer.
    // Keep a bounded tail for delayed marks; fold older updates as we go so
    // a long run does not exhaust a fixed event budget. Never invent step times.
    static final class Walk {
        private final long[] pending = new long[2 * 256];
        private int head, used;
        private long start, stop, folded;
        private boolean invalid;
        long steps, firstUpdate, firstIncrement;

        boolean complete() { return !invalid && stop != 0; }
        private void invalidate() { invalid = true; }

        void mark(String[] a, long now) {
            if (invalid) return;
            if (a.length != 4 || !a[1].equals("0") || stop != 0) { invalidate(); return; }
            long t;
            try { t = Long.parseLong(a[2]); }
            catch (NumberFormatException bad) { invalidate(); return; }
            if (t <= start || t <= folded || t > now || !a[3].equals(start == 0 ? "walk_start" : "walk_stop")) {
                invalidate();
                return;
            }
            if (start == 0) { start = t; return; }
            stop = t;
            while (used > 0) fold();
        }
        private void fold() {
            folded = pending[head];
            add(folded, pending[head + 1]);
            head = (head + 2) % pending.length;
            used -= 2;
        }
        void event(long time, long amount) {
            if (invalid || amount == 0) return;
            if (amount < 0) { invalidate(); return; }
            if (complete()) { add(time, amount); return; }
            if (used == pending.length) fold();
            int next = (head + used) % pending.length;
            pending[next] = time;
            pending[next + 1] = amount;
            used += 2;
        }
        private void add(long time, long amount) {
            if (start == 0 || time < start || (stop != 0 && time > stop)) return;
            if (steps == 0) { firstUpdate = time; firstIncrement = amount; }
            steps += amount;
        }
        String text(long first) {
            if (invalid) return "\n区间记录异常，未归因";
            if (!complete()) return start == 0 ? "" : "\n起止标记不完整，未归因";
            return first == 0 || first > start ? "\n起步时无计数基线，未归因"
                    : "\n区间累计 " + steps + " 步（按计数更新时间）" + (steps == 0 ? "" :
                    fmt("\n起步标记后 %.3f s 首次更新 +%d 步", (firstUpdate - start) / 1e9, firstIncrement));
        }
    }

    // The sensor worker updates statistics directly. UI snapshots are drawn at 5 Hz.
    static final class Reading {
        final int h;
        final boolean framework;
        int fifoMax;
        final float[] history = new float[96];
        final double[] v = new double[5];
        int count, points, raw = -1, accuracy = -1, changes, directions, seen, flushes;
        long first, last, maxDelay = -1, maxBackendDelay = -1;
        double min = Double.POSITIVE_INFINITY, max = Double.NEGATIVE_INFINITY, value, baseline;
        String error = "", flush = "";
        boolean active, stopped;

        final Rotation rotation;
        final Walk walk;
        int updates, mapped, baselineFrames, unreliable, referencePackets, rejectedVectors;
        int firstDspStatus = -1, groupedUpdates, lightOverRange, rawLightOverRange;
        double largestGroup, rawLightMax, lightLimit = Double.NaN, proximityLimit;
        long firstReliable;
        String reference = "", stepSource = "", biasText = "";
        double rawStart = Double.NaN, rawSteps = Double.NaN;
        private boolean mappedBaseline;
        private String stepStatus = "-";
        double reliablePeak = -1, extraMin = Double.POSITIVE_INFINITY, extraMax = Double.NEGATIVE_INFINITY;
        long lastBin = -1;

        Reading(int handle) { this(handle, false); }
        Reading(int type, boolean framework) {
            this.framework = framework;
            h = type;
            walk = h == 19 ? new Walk() : null;
            rotation = h == 11 || h == 15 || h == 20 ? new Rotation() : null;
        }
        private void observation(String[] a) {
            int id = Integer.parseInt(a[4]);
            if (a.length == 13 && id == 1025 && (h == 2 || h == 4 || rotation != null)) {
                // S includes rejected frames and may precede or follow E. Its status
                // describes the trace only, never the current FMQ pose or heading.
                if (firstDspStatus < 0 && (rotation == null || rotation.rawFrames == 0) && !a[12].equals("-"))
                    firstDspStatus = Integer.parseInt(a[12]);
                if (rotation != null) {
                    ++rotation.rawFrames;
                    if (a[12].equals("3")) ++rotation.highFrames;
                }
                if (a[6].equals("0")) ++rejectedVectors;
                return;
            }
            // Raw diagnostics include overrange readings coalesced by ON_CHANGE.
            if (h == 5 && id == 1025 && !a[8].equals("-")) {
                double lux = Double.parseDouble(a[8]);
                if (Double.isFinite(lux) && lux > lightLimit) {
                    ++rawLightOverRange;
                    rawLightMax = Math.max(rawLightMax, lux);
                }
            }
            if ((h == 5 && id == 1025 || h == 8 && id == 769) && !a[9].equals("-")) {
                double extra = Double.parseDouble(a[9]);
                if (!Double.isFinite(extra)) return;
                extraMin = Math.min(extraMin, extra);
                extraMax = Math.max(extraMax, extra);
            }
            if (h != 19) return;
            boolean accepted = a[6].equals("1");
            if (stepSource.equals(STEP_COUNTER)) {
                if (id != 1025 || !accepted) return;
                // f1 is a float on the wire, not the FMQ accumulator. Zero is valid.
                rawSteps = a[8].equals("-") ? Double.NaN : Double.parseDouble(a[8]);
                stepStatus = a[10];
                if (!mappedBaseline) {
                    mappedBaseline = true;
                    rawStart = rawSteps;
                    ++baselineFrames;
                    return;
                }
            } else if (id == 775) {
                ++baselineFrames;
                if (accepted) mappedBaseline = true;
                return;
            } else if (id != 1028) return;
            ++updates;
            if (!accepted) return;
            ++mapped;
            // A pedometer without a preceding 775 can seed the counter with a
            // 1028 instead.
            if (!mappedBaseline) { mappedBaseline = true; return; }
            long received = Long.parseLong(a[2]), event = Long.parseLong(a[3]);
            if (event > 0 && received >= event) maxBackendDelay = Math.max(maxBackendDelay, received - event);
        }
        private String extraText() {
            if (extraMin > extraMax) return "";
            if (h == 8) return fmt("\n接近原始 ADC %.0f – %.0f", extraMin, extraMax);
            return fmt("\nDSP 第二值 %.2f – %.2f（单位待定）", extraMin, extraMax);
        }
        private String stepText() {
            if (h != 19) return "";
            String text;
            if (framework) text = "";
            else if (stepSource.equals(STEP_COUNTER)) text = "\nLSM6DSM · step_counter 物理主计步";
            else if (stepSource.equals(PEDOMETER)) text = "\nQualcomm · pedometer（旧版枚举回退）";
            else text = "\n计步源未标明";
            if (Double.isFinite(rawStart) && Double.isFinite(rawSteps)) {
                text += fmt("\nDSP 原始基线 %.0f → %.0f · 更新 %d", rawStart, rawSteps, updates);
                if (!stepStatus.equals("-")) text += " · 状态 " + stepStatus;
            } else if (updates > 0 || baselineFrames > 0) {
                text += fmt("\nDSP 基线 %d · 更新 %d · 映射 %d", baselineFrames, updates, mapped);
            }
            if (error.isEmpty()) text += walk.text(first);
            if (groupedUpdates > 0) text += fmt("\n全程合并更新 %d 次，单次最多 %.0f 步 · 无逐步时间戳", groupedUpdates, largestGroup);
            if (maxBackendDelay >= 0) text += fmt("\n全程计数更新→后端最大延迟 %.1f ms", maxBackendDelay / 1e6);
            return reference.isEmpty() ? text : text + "\n旧版 LSM6DSM 对照 · " + reference + "（不计入步数）";
        }
        synchronized boolean canMarkWalk() {
            return h == 19 && count > 0 && !stopped && error.isEmpty() && !walk.invalid;
        }
        synchronized void update(String[] a, long now) {
            // Metadata and old CSV replay only. No string parsing in the live sample path.
            switch (a[0]) {
                case "INFO":
                    active = true;
                    if (framework) {
                        fifoMax = Integer.parseInt(a[7]);
                        if (h == 8) proximityLimit = Float.parseFloat(a[2]);
                    }
                    if (h == 5 && a.length > 2 && !a[2].equals("-")) {
                        double limit = Double.parseDouble(a[2]);
                        if (Double.isFinite(limit) && limit > 0) lightLimit = limit;
                    }
                    return;
                case "SRC":
                    if (h == 19 && a.length == 3) stepSource = a[2];
                    return;
                case "K":
                    // Already applied upstream: do not alter E values or their reported accuracy.
                    if ((h == 4 || h == 2) && a.length == 7) {
                        int status = Integer.parseInt(a[3]);
                        boolean valid = status > 0;
                        for (int i = 4; valid && i <= 6; i++) valid = Double.isFinite(Double.parseDouble(a[i]));
                        if (valid) biasText = "\nDSP 零偏已应用 · 状态 " + status;
                        else if (a[2].equals("0")) biasText = "\n尚未收到可用的 DSP 零偏";
                        else biasText = "\nDSP 零偏 · 无有效校准（状态 0）";
                    }
                    return;
                case "M":
                    if (walk != null) walk.mark(a, now);
                    return;
                case "ERR": error = error(a[2]); return;
                case "R": raw = Integer.parseInt(a[3]); return;
                case "S": observation(a); return;
                case "H":
                    if (h != 19) return;
                    switch (a[2]) {
                        case "requested": reference = "等待应答"; break;
                        case "ack": if (referencePackets == 0) reference = "已应答"; break;
                        case "data": reference = (++referencePackets) + " 包"; break;
                        case "error": reference = "接收异常"; break;
                        default: reference = "不可用";
                    }
                    return;
                case "F":
                    flush = framework ? "Android" : a[2].equals("local") ? "本地排空" : "DSP";
                    flushes++;
                    return;
                case "STOP":
                    stopped = true;
                    if (count != Integer.parseInt(a[2]) || flushes != Integer.parseInt(a[3])) error = "计数不符";
                    return;
                case "E": break;
                default: return;
            }
            int n = a.length - 4;
            if (n != dimensions(h) && (framework || n < 1 || n > v.length)) throw new IllegalArgumentException("vector");
            for (int i = 0; i < n; ++i)
                v[i] = framework ? Float.parseFloat(a[4 + i]) : Double.parseDouble(a[4 + i]);
            sample(Long.parseLong(a[2]), now, Integer.parseInt(a[3]), n);
        }
        synchronized void event(long timestamp, long now, int status, float[] values) {
            if (values.length != dimensions(h)) throw new IllegalArgumentException("vector");
            for (int i = 0; i < values.length; ++i) v[i] = values[i];
            sample(timestamp, now, status, values.length);
        }
        private void sample(long timestamp, long now, int status, int n) {
            if (timestamp <= last) throw new IllegalArgumentException("timestamp");
            for (int i = 0; i < n; ++i) if (!Double.isFinite(v[i])) throw new IllegalArgumentException("number");
            if (count == 0) first = timestamp;
            last = timestamp;
            // The first counter event is a snapshot, not a step whose latency can be timed.
            if (now >= timestamp && (h != 19 || count > 0)) maxDelay = Math.max(maxDelay, now - timestamp);
            accuracy = status;
            double previous = value;
            value = v[0];
            if (n > 1) {
                double sum = 0;
                for (int i = 0; i < Math.min(4, n); ++i) sum += v[i] * v[i];
                value = Math.sqrt(sum);
            }
            if (count == 0) baseline = value;
            if (walk != null && now != 0) {
                if (n != 1 || now < timestamp || value < 0 || value != Math.rint(value)) walk.invalidate();
                else if (count > 0) walk.event(timestamp, (long)(value - previous));
            }
            // Use consecutive delivered counts, never an S observation or the baseline itself.
            if (h == 19 && count > 0 && value - previous > 1) {
                ++groupedUpdates;
                largestGroup = Math.max(largestGroup, value - previous);
            }
            if (h == 5 && value > lightLimit) ++lightOverRange;
            if (h == 27 && value >= 0 && value <= 3) directions |= 1 << (int)value;
            if (h == 8) {
                seen |= near(value) ? 1 : 2;
                if (count > 0 && near(value) != near(previous)) ++changes;
            }
            min = Math.min(min, value);
            max = Math.max(max, value);
            ++count;
            if ((h == 2 || h == 4) && firstReliable == 0 && accuracy > 0 && accuracy <= 3)
                firstReliable = timestamp;
            if (h == 4) {
                if (accuracy == 0) ++unreliable;
                if (accuracy > 0 && accuracy <= 3) reliablePeak = Math.max(reliablePeak, value);
            }
            if (rotation != null) {
                if (n < 4 || value < 1e-9 || !Double.isFinite(value)) {
                    rotation.prior = 0;
                    if (h == 20) ++rotation.undefined;
                    else error = "无效四元数，已保留原帧";
                    return;
                }
                rotation.update(v, value, last, first);
                if (!rotation.ready) return;
            }
            long bin = (last - first) / 100000000;
            if (lastBin != bin || h == 8 || h == 27 || h == 19) {
                history[points++ % history.length] = (float)(rotation == null ? value : rotation.turn);
                lastBin = bin;
            }
        }
        private boolean near(double cm) { return cm == 0 || cm < proximityLimit; }
        String valueText() {
            if (h == 27 && raw == 4) return "平放附近 · 原码 4";
            if (count == 0) return raw >= 0 ? "原码 " + raw + " · 暂无输出" :
                    stopped ? (h == 17 ? "未触发" : "无事件") : active ? "等待事件" : "—";
            if (rotation != null) {
                if (rotation.prior == 0) return "本帧无转角";
                return rotation.ready ? fmt("相对 %.1f°", rotation.turn) : stopped ? "无参考帧" : "静置定起点…";
            }
            switch (h) {
                case 5: return fmt("%.1f lx", value);
                case 8: return fmt("%s  ·  %.1f cm", near(value) ? "近" : "远", value);
                case 17: return "已触发";
                case 19: return fmt("%+.0f 步", value - baseline);
                case 27: return fmt("%.0f°", value * 90);
                case 2: return fmt("%.1f µT", value);
                default: return fmt("%.3f %s", value, unit(h));
            }
        }
        private String diagnosticText() {
            String text = biasText;
            if (firstReliable > 0) text += fmt(" · 首次精度标记 ≥ 1：%.2f s", (firstReliable - first) / 1e9);
            if (rotation != null && rotation.rawFrames > 0) {
                text += "\nDSP 原始首帧状态 " + (firstDspStatus < 0 ? "未知" : firstDspStatus)
                        + " · 高精度标记 " + rotation.highFrames + "/" + rotation.rawFrames;
            }
            if (rejectedVectors > 0) text += "\n未映射 " + rejectedVectors + " 帧 · 原值已保留";
            return text;
        }
        String detail() {
            if (!error.isEmpty()) return error + stepText() + diagnosticText();
            if (framework && !active && !stopped) return "尚未开始";
            if (h == 27) return "已见 " + Integer.bitCount(directions) + "/4 个方向" + (raw == 4 ? " · 无有效象限" : rawText());
            if (h == 8) return (seen == 3 ? "已见近、远" : stopped ? "没有切换" : "等待两种状态") + " · 切换 " + changes + " 次" + rawText() + extraText();
            if (h == 17) return count == 0 ? (stopped ? "本轮未触发" : "等待一次显著运动") : "本轮不再重复触发";
            if (count == 0) return (stopped ? "未收到事件" : active ? "已订阅，等待首帧" : "尚未开始") + stepText() + diagnosticText();
            if (h == 5) return fmt("最低 %.1f   最高 %.1f lx", min, max) + (min == max ? " · 无变化" : "")
                    + (lightOverRange > 0 ? fmt("\n%d 帧超出声明量程 %.1f lx · 保留原值", lightOverRange, lightLimit)
                    : rawLightOverRange > 0 ? fmt("\nDSP 越界 %d 帧，峰值 %.1f lx · FMQ 上限 %.1f lx", rawLightOverRange, rawLightMax, lightLimit) : "")
                    + extraText();
            if (h == 19) return fmt(framework ? "系统基线 %.0f   当前 %.0f" : "FMQ 起点 %.0f   当前 %.0f", baseline, value)
                    + (count == 1 ? " · 仅基线" : "") + stepText();
            if (rotation != null) {
                String pose = rotation.prior == 0 ? "本帧不计算倾角" : rotation.ready
                        ? fmt("屏幕倾角 %.1f°   |q| %.5f", rotation.tilt, value) : "首秒不计入相对转角";
                return pose + rotation.jumps() + diagnosticText();
            }
            String axes = fmt("X %.3f    Y %.3f    Z %.3f", v[0], v[1], v[2]);
            if (h == 4) return axes + fmt("\n峰值 %.2f rad/s · %.0f°/s", max, Math.toDegrees(max)) +
                    (unreliable == 0 ? "" : fmt("\n不可靠 %d 帧", unreliable) +
                            (reliablePeak < 0 ? "" : fmt(" · 排除后峰值 %.2f rad/s", reliablePeak))) + diagnosticText();
            return axes + diagnosticText();
        }
        String rawText() { return raw < 0 ? "" : " · DSP 原码 " + raw; }
        String footer(boolean batch) {
            String text = count + " 帧";
            if (last > first && h != 8 && h != 27 && h != 19)
                text += fmt("  ·  %.1f Hz", (count - 1) * 1e9 / (last - first));
            if (maxDelay >= 0 && h == 19) text += fmt("  ·  全程计数更新→App 最大延迟 %.1f ms", maxDelay / 1e6);
            else if (batch && maxDelay >= 0) text += fmt("  ·  最大到达差 %.0f ms", maxDelay / 1e6);
            else if ((!framework || h == 1 || h == 2 || h == 4) && accuracy >= 0 && accuracy < ACCURACY.length)
                text += "  ·  标记：" + ACCURACY[accuracy];
            if (batch && framework && active) text += "  ·  FIFO 上限 " + fifoMax + " 帧";
            if (flushes > 0) text += framework ? "  ·  Android 排空完成" : "  ·  Flush " + flush;
            return text;
        }
    }
    private Lab() {}
}
