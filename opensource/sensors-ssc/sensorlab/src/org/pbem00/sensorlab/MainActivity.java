// SPDX-License-Identifier: Apache-2.0
package org.pbem00.sensorlab;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.Sensor;
import android.hardware.SensorManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.text.format.DateFormat;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class MainActivity extends Activity {
    private static final int INK = 0xff153538, TEAL = 0xff086956, GREY = 0xff526c70,
            PAPER = 0xfff2f6f5, WHITE = Color.WHITE, MINT = 0xff69ebba, AMBER = 0xff9d451a;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService io = Executors.newSingleThreadExecutor();
    private static final int ANDROID = 0, ARCHIVE = 1, PERMISSION = 1, EXPORT = 2;
    private final HandlerThread sensorThread = new HandlerThread("SensorLab");
    private Handler worker;
    private SensorManager manager;
    private final TextView[] tabs = new TextView[Lab.TITLES.length];
    private final Records[][] history = new Records[2][tabs.length];
    private final int[] totals = new int[2];
    private boolean[][] files;
    private LinearLayout readings;
    private TextView link, heading, hint, status, start, export, progress, mark, caption, help;
    private int markCount, selected, mode;
    private volatile int selection;
    private String availability = "", notice = "";
    private boolean recording, checking, stopping, resumed, loading, exporting, requesting;
    private Row[] rows = new Row[0];
    private Bridge current;
    private long started;
    private int dp(int n) { return Math.round(n * getResources().getDisplayMetrics().density); }
    private LinearLayout box(boolean vertical) {
        LinearLayout b = new LinearLayout(this);
        b.setOrientation(vertical ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        if (!vertical) b.setGravity(Gravity.CENTER_VERTICAL);
        return b;
    }
    private GradientDrawable shape(int color, int radius) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(color);
        d.setCornerRadius(dp(radius));
        return d;
    }
    private LinearLayout.LayoutParams lp(int w, int h, int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(w, h);
        p.topMargin = dp(top);
        return p;
    }
    private void flex(LinearLayout parent, View v, int height, int gap) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, height, 1);
        p.leftMargin = dp(gap);
        parent.addView(v, p);
    }
    private TextView text(String value, int sp, int color, boolean bold) {
        TextView v = new TextView(this);
        v.setText(value);
        v.setTextSize(sp);
        v.setTextColor(color);
        v.setIncludeFontPadding(false);
        if (bold) v.setTypeface(Typeface.DEFAULT_BOLD);
        return v;
    }
    private TextView action(String value, int size, int fg, int bg) {
        TextView v = text(value, size, fg, true);
        v.setGravity(Gravity.CENTER);
        v.setMinHeight(dp(46));
        v.setBackground(shape(bg, 13));
        v.setFocusable(true);
        v.setClickable(true);
        return v;
    }
    private void toast(String message) { Toast.makeText(this, message, Toast.LENGTH_SHORT).show(); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().setDecorFitsSystemWindows(false);
        sensorThread.start();
        worker = new Handler(sensorThread.getLooper());
        LinearLayout page = box(true);
        page.setBackgroundColor(PAPER);
        LinearLayout bar = box(true);
        bar.setBackgroundColor(INK);
        page.setOnApplyWindowInsetsListener((v, insets) -> {
            Insets safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            page.setPadding(safe.left, 0, safe.right, safe.bottom);
            bar.setPadding(dp(18), safe.top + dp(8), dp(18), dp(15));
            return insets;
        });
        LinearLayout header = box(false);
        TextView title = text("R17   /   传感器测试", 19, WHITE, true);
        flex(header, title, -2, 0);
        link = action("历史 FMQ", 14, MINT, 0x00000000);
        link.setMinWidth(dp(90));
        link.setOnClickListener(v -> {
            if (current == null) {
                mode = mode == ANDROID ? ARCHIVE : ANDROID;
                select(selected);
            }
        });
        header.addView(link);
        bar.addView(header);
        heading = text("", 13, 0xffb8d2cd, false);
        bar.addView(heading);
        page.addView(bar);
        ScrollView scroll = new ScrollView(this);
        scroll.setVerticalScrollBarEnabled(false);
        LinearLayout body = box(true);
        body.setPadding(dp(15), dp(14), dp(15), dp(20));
        scroll.addView(body);
        page.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        LinearLayout sub = box(false);
        flex(sub, text("选择测试项目", 15, INK, true), -2, 0);
        progress = text("", 12, GREY, false);
        sub.addView(progress);
        body.addView(sub);
        for (int j = 0; j < 2; ++j) {
            LinearLayout strip = box(false);
            for (int i = j * 3; i < j * 3 + 3; ++i) {
                final int index = i;
                tabs[i] = action(Lab.TITLES[i], 13, GREY, WHITE);
                tabs[i].setOnClickListener(v -> { if (current == null) select(index); });
                flex(strip, tabs[i], -2, i % 3 == 0 ? 0 : 7);
            }
            body.addView(strip, lp(-1, -2, j == 0 ? 11 : 7));
        }
        hint = text("", 14, INK, false);
        hint.setLineSpacing(dp(3), 1);
        hint.setPadding(dp(13), dp(11), dp(13), dp(11));
        hint.setBackground(shape(0xffe0efea, 13));
        body.addView(hint, lp(-1, -2, 12));
        mark = action("准备起步", 15, WHITE, INK);
        mark.setOnClickListener(v -> {
            if (canMark()) {
                current.mark(markCount == 0);
                ++markCount;
                refresh();
            }
        });
        body.addView(mark, lp(-1, -2, 10));
        caption = text("", 13, TEAL, true);
        body.addView(caption, lp(-1, -2, 14));
        readings = box(true);
        body.addView(readings);
        help = text("", 12, GREY, false);
        body.addView(help, lp(-1, -2, 14));
        LinearLayout footer = box(true);
        footer.setBackgroundColor(WHITE);
        footer.setPadding(dp(16), dp(9), dp(16), dp(11));
        status = text("准备就绪", 13, GREY, false);
        status.setGravity(Gravity.CENTER);
        footer.addView(status);
        LinearLayout buttons = box(false);
        start = action("开始测试", 16, WHITE, TEAL);
        export = action("导出记录", 14, TEAL, 0xffe4f1ed);
        start.setOnClickListener(v -> startOrStop());
        export.setOnClickListener(v -> export());
        flex(buttons, start, dp(50), 0);
        LinearLayout.LayoutParams ep = lp(dp(112), dp(50), 0);
        ep.leftMargin = dp(10);
        buttons.addView(export, ep);
        footer.addView(buttons, lp(-1, -2, 9));
        page.addView(footer);
        setContentView(page);
        page.post(() -> {
            android.view.WindowInsetsController bars = page.getWindowInsetsController();
            if (bars != null) bars.setSystemBarsAppearance(
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS,
                    android.view.WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
        });
        mode = state == null ? ANDROID : state.getInt("mode");
        select(state == null ? 0 : state.getInt("selected"));
        inspect();
        // Keep history and export available even if lookup of SensorService blocks.
        io.execute(() -> {
            File dir = getFilesDir();
            boolean[][] found = new boolean[2][tabs.length];
            for (int m = 0; m < found.length; ++m) for (int i = 0; i < tabs.length; ++i)
                found[m][i] = Records.file(dir, i, m == ANDROID).isFile();
            ui.post(() -> {
                if (isDestroyed()) return;
                files = found;
                for (int m = 0; m < found.length; ++m) for (boolean exists : found[m]) if (exists) ++totals[m];
                select(selected);
            });
        });
    }
    private final Runnable slowService = () -> {
        availability = "传感器服务未响应，可查看或导出历史记录";
        refresh();
    };
    // Enumeration only. No registration on launch, resume, tab selection or intent delivery.
    private void inspect() {
        checking = true;
        availability = "正在查询系统传感器…";
        refresh();
        ui.postDelayed(slowService, 4000);
        worker.post(() -> {
            SensorManager service = null;
            int count = 0;
            try {
                service = getSystemService(SensorManager.class);
                if (service != null) count = service.getSensorList(Sensor.TYPE_ALL).size();
            } catch (RuntimeException ignored) { service = null; }
            final SensorManager result = service;
            final int n = count;
            ui.post(() -> {
                if (isDestroyed()) return;
                ui.removeCallbacks(slowService);
                checking = false;
                manager = n == 0 ? null : result;
                availability = result == null ? "系统传感器服务不可用，请检查服务和 Registry" : n == 0
                        ? "系统未列出传感器，请检查服务和 Registry" : "Android SensorManager  ·  系统可见 " + n + " 项";
                refresh();
            });
        });
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        refresh();
    }
    private void select(int index) {
        selected = index;
        for (int i = 0; i < tabs.length; i++) {
            tabs[i].setTextColor(i == selected ? WHITE : INK);
            tabs[i].setBackground(shape(i == selected ? TEAL : WHITE, 12));
            tabs[i].setSelected(i == selected);
        }
        notice = "";
        boolean android = mode == ANDROID;
        link.setText(android ? "历史记录 " + totals[ARCHIVE] + "/6" : "返回测试");
        hint.setText(android ? Lab.STEPS[index] : "这是旧版独立 FMQ 记录，不是当前系统读数。选择项目查看，导出保留原始行。历史记录不会被 Android 测试替换。");
        help.setText(android ? "仅记录系统回调，不改校准。每项保留最近一次完整测试。只导出 Android 记录，旧记录请从右上角进入。"
                : "历史记录仅供查阅。导出包含所有已保存的旧项目，不包含新的 Android 记录。");
        int token = ++selection;
        int source = mode;
        loading = files == null || files[source][index] && history[source][index] == null;
        if (history[source][index] != null && history[source][index].incomplete) notice = "记录不完整，请核对导出文件";
        display(history[source][index]);
        if (!loading || files == null) return;
        io.execute(() -> {
            if (token != selection) return;
            Records read = null;
            try { read = Records.load(getFilesDir(), index, android); }
            catch (IOException | RuntimeException ignored) { /* Export remains available. */ }
            final Records result = read;
            ui.post(() -> {
                if (token != selection || isDestroyed()) return;
                loading = false;
                history[source][index] = result;
                if (result == null) notice = "无法回放，仍可导出原文件";
                else if (result.incomplete) notice = "记录不完整，请核对导出文件";
                display(result);
            });
        });
    }
    private void display(Records records) {
        readings.removeAllViews();
        if (loading) caption.setText("正在读取记录…");
        else if (recording) caption.setText("本轮  ·  Android 系统回调");
        else if (records != null) caption.setText((mode == ARCHIVE ? "历史 FMQ" : "上次 Android 测试") + "  ·  "
                + DateFormat.format("yyyy-MM-dd HH:mm:ss", records.timeMs));
        else caption.setText(files[mode][selected] ? "记录读取失败" : mode == ARCHIVE ? "本项没有旧记录" : "本项尚无 Android 记录");
        if (records == null && mode == ANDROID && !loading) records = new Records(selected, true, 0);
        rows = new Row[records == null ? 0 : records.data.length];
        for (int i = 0; i < rows.length; i++) rows[i] = new Row(records.data[i]);
        refresh();
    }
    private void startOrStop() {
        if (!resumed || requesting || exporting) return;
        if (current != null) {
            if (!stopping) {
                stopping = true;
                if (recording) current.stop(); else current.cancel();
                refresh();
            }
        } else if (mode == ARCHIVE) {
            mode = ANDROID;
            select(selected);
        } else if (!checking && !loading) {
            if (manager == null) inspect();
            else if (selected == Lab.WALK && checkSelfPermission(Manifest.permission.ACTIVITY_RECOGNITION) != PackageManager.PERMISSION_GRANTED) {
                requesting = true;
                requestPermissions(new String[]{Manifest.permission.ACTIVITY_RECOGNITION}, PERMISSION);
            } else begin();
        }
    }
    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code != PERMISSION) return;
        requesting = false;
        notice = results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED
                ? "已授权，请点开始测试" : "计步器需要身体活动权限，可在应用设置中授权";
        refresh();
    }
    private void begin() {
        stopping = recording = false;
        markCount = 0;
        notice = "";
        final Bridge b = new Bridge(worker, manager, selected, () -> ui.post(this::complete));
        current = b;
        started = SystemClock.elapsedRealtime();
        refresh();
        worker.post(() -> b.start(getApplicationContext(), () -> ui.post(() -> {
            if (current != b || stopping || !resumed) return;
            recording = true;
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            display(b.records);
        })));
    }
    private void complete() {
        Bridge b = current;
        if (b == null || isDestroyed()) return;
        current = null;
        recording = stopping = false;
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (b.saved) {
            history[ANDROID][selected] = b.records;
            if (!files[ANDROID][selected]) ++totals[ANDROID];
            files[ANDROID][selected] = true;
            notice = "已停止并保存本次 Android 记录";
        } else notice = b.issue + " · 未覆盖记录";
        display(history[ANDROID][selected]);
    }
    private boolean canMark() {
        return resumed && recording && selected == Lab.WALK && !stopping && markCount < 2
                && current.records.find(19).canMarkWalk();
    }
    private final Runnable ticker = this::drawReadings;
    private void drawReadings() {
        for (Row row : rows) row.draw();
        if (!recording || stopping || !resumed) return;
        long seconds = (SystemClock.elapsedRealtime() - started) / 1000;
        progress.setText("采集  " + seconds + " 秒");
        if (selected == Lab.WALK) {
            boolean enabled = canMark();
            mark.setEnabled(enabled);
            mark.setAlpha(enabled ? 1 : .58f);
            mark.setText(markCount == 2 ? "已标记起止 · 请静置等待" : !enabled ? "等待有效计步基线…" : markCount == 0 ? "准备起步" : "已走完");
        }
        boolean silent = false;
        if (seconds >= 5) for (Row row : rows) if (row.r.h != 17 && row.r.h != 27 && row.count == 0) silent = true;
        status.setText(silent ? "仍有通路无事件，请检查系统传感器服务" : "仅前台采集 · 离开页面将取消本轮");
        ui.postDelayed(ticker, 200);
    }
    private void refresh() {
        ui.removeCallbacks(ticker);
        boolean busy = current != null;
        boolean archive = mode == ARCHIVE;
        heading.setText(archive ? "历史记录  ·  独立 FMQ  ·  只读" : availability);
        link.setEnabled(!busy && !requesting);
        link.setAlpha(busy ? .45f : 1);
        for (int i = 0; i < tabs.length; i++) {
            tabs[i].setEnabled(!busy && !requesting);
            tabs[i].setAlpha(!busy || i == selected ? 1 : .58f);
        }
        mark.setVisibility(recording && selected == Lab.WALK && !stopping ? View.VISIBLE : View.GONE);
        if (!busy) progress.setText("已记录  " + totals[mode] + " / 6");
        export.setEnabled(totals[mode] > 0 && !busy && !exporting && !requesting);
        export.setText(archive ? "导出历史" : "导出记录");
        export.setAlpha(export.isEnabled() ? 1 : .45f);
        start.setText(busy ? stopping ? "正在停止…" : recording ? "停止并记录" : "取消启动"
                : archive ? "返回测试" : checking ? "正在查询" : manager == null ? "重查服务" : "开始测试");
        start.setEnabled(!exporting && !requesting && !stopping && (archive || !checking && !loading));
        start.setAlpha(start.isEnabled() ? 1 : .58f);
        start.setBackground(shape(busy ? 0xffa44a26 : TEAL, 13));
        status.setTextColor(!archive && manager == null && !checking ? AMBER : GREY);
        if (busy) status.setText(stopping ? "正在停止并注销传感器" : "正在注册系统传感器");
        else if (exporting) status.setText("正在导出…");
        else if (!notice.isEmpty()) status.setText(notice);
        else if (archive) status.setText("旧记录只读 · 不会启动采集");
        else if (manager == null) status.setText(availability);
        else if (loading) status.setText("正在读取记录…");
        else if (files[ANDROID][selected]) status.setText("新测试保存后会替换本项 Android 记录");
        else status.setText("点开始测试后才采集 · 离开页面将取消");
        drawReadings();
    }
    private final class Row {
        final Lab.Reading r;
        final TextView value, detail, footer;
        final Trend graph;
        int count = -1, flushes;
        Row(Lab.Reading item) {
            r = item;
            LinearLayout card = box(true);
            card.setBackground(shape(WHITE, 16));
            card.setPadding(dp(13), dp(13), dp(13), dp(12));
            LinearLayout line = box(false);
            TextView label = text(Lab.name(r.h), 15, INK, true);
            flex(line, label, -2, 0);
            value = text("", 16, TEAL, true);
            line.addView(value);
            card.addView(line);
            detail = text("", 13, GREY, false);
            card.addView(detail, lp(-1, -2, 6));
            graph = new Trend(r);
            card.addView(graph, lp(-1, dp(28), 8));
            footer = text("", 12, GREY, false);
            card.addView(footer, lp(-1, -2, 7));
            readings.addView(card, lp(-1, -2, 10));
        }
        void draw() {
            String reading, explanation, metadata;
            boolean showGraph, ok;
            synchronized (r) {
                if (count == r.count && flushes == r.flushes && r.walk == null) return;
                count = r.count;
                flushes = r.flushes;
                reading = r.valueText();
                explanation = r.detail();
                ok = r.error.isEmpty();
                metadata = (r.framework ? "类型 " : "旧 H") + r.h + "   " + r.footer(selected == Lab.BATCH);
                showGraph = r.points > 1 && r.h != 17;
            }
            value.setText(reading);
            detail.setText(explanation);
            detail.setTextColor(ok ? GREY : AMBER);
            footer.setText(metadata);
            graph.setVisibility(showGraph ? View.VISIBLE : View.GONE);
            if (showGraph) graph.invalidate();
        }
    }
    private final class Trend extends View {
        final Lab.Reading data;
        final Paint pen = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Path line = new Path();
        Trend(Lab.Reading r) { super(MainActivity.this); data = r; }
        @Override protected void onDraw(Canvas canvas) {
            int h = getHeight(), w = getWidth();
            pen.setStyle(Paint.Style.STROKE);
            pen.setStrokeWidth(dp(1));
            pen.setColor(0xffe1eeeb);
            canvas.drawLine(0, h * .5f, w, h * .5f, pen);
            synchronized (data) {
                int size = data.history.length, count = Math.min(size, data.points);
                if (count < 2) return;
                line.reset();
                for (int i = 0; i < count; i++) {
                    double v = data.history[(data.points - count + i) % size];
                    float unit = data.rotation != null ? (float)(v / 180) :
                            data.max == data.min ? .5f : (float)((v - data.min) / (data.max - data.min));
                    float y = (.9f - .8f * unit) * h;
                    float x = i * w / (float)(count - 1);
                    if (data.h == 20) { line.moveTo(x, y); line.lineTo(x + dp(1), y); }
                    else if (i == 0) line.moveTo(x, y);
                    else line.lineTo(x, y);
                }
            }
            pen.setStrokeWidth(dp(2));
            pen.setColor(0xff179976);
            canvas.drawPath(line, pen);
        }
    }
    private void export() {
        if (current != null || totals[mode] == 0 || exporting) return;
        String prefix = mode == ARCHIVE ? "R17-SensorLab-FMQ-" : "R17-SensorLab-Android-";
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("text/csv").putExtra(Intent.EXTRA_TITLE, prefix + System.currentTimeMillis() + ".csv");
        try { startActivityForResult(i, EXPORT + mode); }
        catch (ActivityNotFoundException e) { toast("系统没有可用的文件选择器"); }
    }
    @Override protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if ((code != EXPORT && code != EXPORT + ARCHIVE) || result != RESULT_OK || data == null || data.getData() == null) return;
        Uri dest = data.getData();
        exporting = true;
        refresh();
        io.execute(() -> {
            boolean ok = false;
            try (OutputStream out = getContentResolver().openOutputStream(dest, "wt")) {
                if (out == null) throw new IOException("output");
                Records.export(getFilesDir(), code == EXPORT, out);
                ok = true;
            } catch (IOException | RuntimeException e) { ok = false; }
            final String message = ok ? (code == EXPORT ? "已导出 Android 记录" : "已导出旧版 FMQ 记录") : "导出失败，应用内记录仍保留";
            ui.post(() -> {
                if (isDestroyed()) return;
                exporting = false;
                toast(message);
                refresh();
            });
        });
    }
    @Override protected void onPause() {
        resumed = false;
        ui.removeCallbacks(ticker);
        if (current != null) {
            stopping = true;
            current.cancel();
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        }
        super.onPause();
    }
    @Override protected void onSaveInstanceState(Bundle out) {
        out.putInt("selected", selected);
        out.putInt("mode", mode);
        super.onSaveInstanceState(out);
    }
    @Override protected void onDestroy() {
        if (current != null) current.cancel();
        current = null;
        ++selection;
        ui.removeCallbacksAndMessages(null);
        sensorThread.quitSafely();
        io.shutdown();
        super.onDestroy();
    }
}
