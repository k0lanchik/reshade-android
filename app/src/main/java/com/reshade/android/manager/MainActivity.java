package com.reshade.android.manager;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * ReShade Android Manager: a framework-only (no AndroidX) dashboard that
 *   - reports root / Zygisk / module status,
 *   - installs/updates the bundled Zygisk module through root,
 *   - lets the user select target games and writes targets.conf,
 *   - deploys shaders/textures to /sdcard/ReShade,
 *   - exports the module zip and libreshade_android.so into Download.
 */
public class MainActivity extends Activity {
    private static final String PREFS = "reshade_manager";
    private static final String PREF_TARGETS = "targets";
    private static final int REQ_STORAGE_LEGACY = 4107;

    private static final int COLOR_BG = 0xFF090E18;
    private static final int COLOR_SURFACE = 0xFF121A2A;
    private static final int COLOR_SURFACE_ALT = 0xFF1B2A44;
    private static final int COLOR_STROKE = 0xFF22314A;
    private static final int COLOR_ACCENT = 0xFF4FC3F7;
    private static final int COLOR_ACCENT_DARK = 0xFF1E6FA8;
    private static final int COLOR_TEXT = 0xFFF2F6FC;
    private static final int COLOR_TEXT_DIM = 0xFF9FB0C8;
    private static final int COLOR_SUCCESS = 0xFF66D68A;
    private static final int COLOR_WARNING = 0xFFFFC266;
    private static final int COLOR_DANGER = 0xFFFF7B72;

    private final ExecutorService io = Executors.newSingleThreadExecutor();
    private final Handler main = new Handler(Looper.getMainLooper());
    private final LinkedHashSet<String> selectedTargets = new LinkedHashSet<>();

    private SharedPreferences prefs;
    private boolean rootAvailable = false;
    private boolean moduleInstalled = false;
    private boolean moduleDisabled = false;
    private int zygiskState = -1; // 1 enabled, 0 disabled, -1 unknown
    private boolean busy = false;
    private boolean pendingExtract = false;
    private int scannedAppCount = 0;

    private TextView statusRootValue;
    private TextView statusRootManagerValue;
    private TextView statusZygiskValue;
    private TextView statusModuleValue;
    private TextView statusStorageValue;
    private TextView statusSummary;
    private TextView actionResult;
    private TextView gamesCount;
    private TextView gamesContainerHint;
    private TextView shaderPathValue;
    private LinearLayout gamesContainer;

    private Button btnRefresh;
    private Button btnLogs;
    private Button btnInstallModule;
    private Button btnExtractShaders;
    private Button btnExportModule;
    private Button btnExportLib;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().setStatusBarColor(COLOR_BG);
        getWindow().setNavigationBarColor(COLOR_BG);

        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        Set<String> saved = prefs.getStringSet(PREF_TARGETS, Collections.<String>emptySet());
        if (saved != null) selectedTargets.addAll(saved);

        setContentView(buildContentView());
        updateGamesCount();
        updateStorageStatus();

        io.execute(new Runnable() {
            @Override
            public void run() {
                boolean hasModuleZip = ModuleAssets.moduleZipAvailable(MainActivity.this);
                if (!hasModuleZip) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setActionResult("❌ В APK отсутствует встроенный модуль (ReShade-Android-Module.zip). Пересоберите проект.", COLOR_DANGER);
                        }
                    });
                }
            }
        });

        refreshStatus();
        loadApplications();
    }

    @Override
    protected void onResume() {
        super.onResume();
        updateStorageStatus();
        if (pendingExtract && hasStorageAccess()) {
            pendingExtract = false;
            extractShadersNow();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        io.shutdownNow();
    }

    // ---------------------------------------------------------------------
    // UI construction
    // ---------------------------------------------------------------------

    private int dp(float value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable rounded(int fill, float radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setShape(GradientDrawable.RECTANGLE);
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        return d;
    }

    private GradientDrawable cardBackground() {
        GradientDrawable d = rounded(COLOR_SURFACE, 18f);
        d.setStroke(dp(1f), COLOR_STROKE);
        return d;
    }

    private LinearLayout.LayoutParams matchWrap(int topMarginDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(topMarginDp);
        return lp;
    }

    private TextView makeText(String text, float sizeSp, int color, boolean bold) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, sizeSp);
        tv.setTextColor(color);
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setLineSpacing(dp(2f), 1.0f);
        return tv;
    }

    private Button makeButton(String text, boolean primary) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setTextColor(primary ? 0xFFFFFFFF : COLOR_ACCENT);
        b.setBackground(rounded(primary ? COLOR_ACCENT_DARK : COLOR_SURFACE_ALT, 12f));
        b.setPadding(dp(12f), dp(11f), dp(12f), dp(11f));
        b.setMinHeight(dp(46f));
        b.setGravity(Gravity.CENTER);
        b.setStateListAnimator(null);
        return b;
    }

    private View buildContentView() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(COLOR_BG);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(16f), dp(18f), dp(16f), dp(28f));
        scroll.addView(root, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Header
        TextView title = makeText("ReShade Android", 29f, COLOR_TEXT, true);
        root.addView(title);
        TextView subtitle = makeText("Менеджер • GLES 3.x инжектор • arm64-v8a • v" + ModuleAssets.VERSION,
                12.5f, COLOR_TEXT_DIM, false);
        LinearLayout.LayoutParams subLp = matchWrap(2);
        root.addView(subtitle, subLp);

        buildStatusCard(root);
        buildActionsCard(root);
        buildGamesCard(root);
        buildGuideCard(root);
        return scroll;
    }

    private LinearLayout addCard(LinearLayout parent, String title) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(16f), dp(15f), dp(16f), dp(16f));
        card.setBackground(cardBackground());
        card.setLayoutParams(matchWrap(14));
        parent.addView(card);
        if (title != null) {
            TextView tv = makeText(title, 16f, COLOR_ACCENT, true);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.bottomMargin = dp(9f);
            card.addView(tv, lp);
        }
        return card;
    }

    private TextView addStatusRow(LinearLayout card, String label, String initialValue, int color) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rowLp.topMargin = dp(5f);
        rowLp.bottomMargin = dp(5f);
        card.addView(row, rowLp);

        TextView labelView = makeText(label, 14f, COLOR_TEXT_DIM, false);
        row.addView(labelView, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView valueView = makeText(initialValue, 14f, color, true);
        valueView.setGravity(Gravity.END);
        row.addView(valueView, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return valueView;
    }

    private void buildStatusCard(LinearLayout root) {
        LinearLayout card = addCard(root, "Состояние системы");
        statusRootValue = addStatusRow(card, "Root", "проверка…", COLOR_TEXT_DIM);
        statusRootManagerValue = addStatusRow(card, "Root-менеджер", "проверка…", COLOR_TEXT_DIM);
        statusZygiskValue = addStatusRow(card, "Zygisk", "проверка…", COLOR_TEXT_DIM);
        statusModuleValue = addStatusRow(card, "Zygisk-модуль", "проверка…", COLOR_TEXT_DIM);
        statusStorageValue = addStatusRow(card, "Доступ к /sdcard", "проверка…", COLOR_TEXT_DIM);

        statusSummary = makeText("Проверяю окружение…", 12.5f, COLOR_TEXT_DIM, false);
        LinearLayout.LayoutParams slp = matchWrap(8);
        slp.bottomMargin = dp(4f);
        card.addView(statusSummary, slp);

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams blp = matchWrap(10);
        card.addView(buttons, blp);

        btnRefresh = makeButton("Обновить статус", false);
        btnLogs = makeButton("Лог ReShade", false);
        LinearLayout.LayoutParams lp1 = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lp1.rightMargin = dp(5f);
        LinearLayout.LayoutParams lp2 = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lp2.leftMargin = dp(5f);
        buttons.addView(btnRefresh, lp1);
        buttons.addView(btnLogs, lp2);
        btnRefresh.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                refreshStatus();
            }
        });
        btnLogs.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                showLogs();
            }
        });
    }

    private void buildActionsCard(LinearLayout root) {
        LinearLayout card = addCard(root, "Быстрые действия");

        btnInstallModule = makeButton("Установить / обновить Zygisk-модуль (root)", true);
        card.addView(btnInstallModule, matchWrap(0));
        btnInstallModule.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                confirmInstallModule();
            }
        });

        btnExtractShaders = makeButton("Развернуть шейдеры в /sdcard/ReShade", false);
        card.addView(btnExtractShaders, matchWrap(9));
        btnExtractShaders.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                extractShadersClicked();
            }
        });

        LinearLayout exportRow = new LinearLayout(this);
        exportRow.setOrientation(LinearLayout.HORIZONTAL);
        card.addView(exportRow, matchWrap(9));

        btnExportModule = makeButton("Экспорт модуля .zip", false);
        btnExportLib = makeButton("Экспорт libreshade.so", false);
        btnExportModule.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        btnExportLib.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        LinearLayout.LayoutParams elp1 = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        elp1.rightMargin = dp(5f);
        LinearLayout.LayoutParams elp2 = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        elp2.leftMargin = dp(5f);
        exportRow.addView(btnExportModule, elp1);
        exportRow.addView(btnExportLib, elp2);
        btnExportModule.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                exportModuleClicked();
            }
        });
        btnExportLib.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                exportLibraryClicked();
            }
        });

        TextView note = makeText("Экспорт сохраняет файлы в Download/ReShadeAndroid. "
                + "Для записи в /sdcard/ReShade Managerу нужно разрешение «Доступ ко всем файлам».",
                12f, COLOR_TEXT_DIM, false);
        LinearLayout.LayoutParams nlp = matchWrap(7);
        card.addView(note, nlp);

        actionResult = makeText("Готово к работе. Для Zygisk-инъекции нужен root и включённый Zygisk.",
                13f, COLOR_ACCENT, false);
        LinearLayout.LayoutParams alp = matchWrap(10);
        card.addView(actionResult, alp);
    }

    private void buildGamesCard(LinearLayout root) {
        LinearLayout card = addCard(root, "Игры и приложения");
        TextView desc = makeText("Отметьте игры, в которые Zygisk-модуль должен внедрять ReShade. "
                + "Список сохраняется в targets.conf и применяется при следующем запуске игры.",
                12.5f, COLOR_TEXT_DIM, false);
        card.addView(desc);

        gamesCount = makeText("Сканирование…", 12.5f, COLOR_ACCENT, true);
        LinearLayout.LayoutParams clp = matchWrap(6);
        clp.bottomMargin = dp(4f);
        card.addView(gamesCount, clp);

        gamesContainer = new LinearLayout(this);
        gamesContainer.setOrientation(LinearLayout.VERTICAL);
        card.addView(gamesContainer, matchWrap(2));

        gamesContainerHint = makeText("Сканирование установленных приложений…", 13f, COLOR_TEXT_DIM, false);
        gamesContainer.addView(gamesContainerHint);
    }

    private void buildGuideCard(LinearLayout root) {
        LinearLayout card = addCard(root, "Шейдеры и инструкция");
        shaderPathValue = makeText("Папка шейдеров: /sdcard/ReShade (ещё не развёрнуты)", 12.5f, COLOR_TEXT_DIM, false);
        card.addView(shaderPathValue);

        String guide = ""
                + "Zygisk (root)\n"
                + "1. Нажмите «Установить / обновить Zygisk-модуль» и перезагрузите устройство.\n"
                + "2. Включите Zygisk в Magisk (Настройки → Zygisk), а на KernelSU/APatch установите и включите Zygisk Next.\n"
                + "3. Отметьте игру в списке выше. При старте игры модуль сам скопирует встроенные шейдеры и текстуры в её приватную папку files/reshade — разрешения на доступ к памяти игре не нужны.\n"
                + "4. В игре нажмите плавающую кнопку «FX» справа сверху или проведите тремя пальцами. Меню ImGui: включение ReShade, эффекты (Vibrance, CAS, SMAA, Bloom), ползунки uniform-переменных, FPS, Reload shaders, Save config. Касания при открытом меню перехватываются, при закрытом — уходят игре.\n"
                + "5. Настройки сохраняются в files/reshade/reshade.ini внутри игры. Дополнительные .fx можно положить в /sdcard/ReShade/Shaders (если у игры есть доступ к памяти) или в files/reshade/Shaders игры.\n\n"
                + "Без root (патч APK / wrap.sh)\n"
                + "1. Нажмите «Экспорт libreshade.so» — файл libreshade_android-arm64-v8a.so появится в Download/ReShadeAndroid.\n"
                + "2. Патч APK: добавьте библиотеку в lib/arm64-v8a/libreshade_android.so и вызовите System.loadLibrary(\"reshade_android\") в Application/Activity (через smali), затем переподпишите APK. Альтернатива — wrap.sh с LD_PRELOAD.\n"
                + "3. Разверните шейдеры в /sdcard/ReShade (кнопка выше) или скопируйте папки Shaders/Textures в files/reshade игры.\n"
                + "4. Запустите игру: оверлей и GLES-хуки стартуют из конструктора библиотеки/JNI_OnLoad.\n\n"
                + "Что реализовано в v" + ModuleAssets.VERSION + "\n"
                + "• Хуки EGL/GLES через ShadowHook: eglSwapBuffers (+Damage), eglMakeCurrent/DestroyContext, glBindFramebuffer, glViewport, glClear/ClearBuffer*, glDrawArrays/Elements (включая instanced/base vertex/indirect), glBlitFramebuffer, glGetIntegerv.\n"
                + "• Захват кадра из default FBO (0) в offscreen FBO без glReadPixels; блит в текстуру и обратная композиция.\n"
                + "• ReShade .fx: реальный парсер/препроцессор, GLSL codegen → glslang → SPIRV-Cross GLES 3.20; multi-pass, render targets, uniform-буфер, LUT/текстуры, depth-текстура.\n"
                + "• ImGui 1.91.9b + imgui_impl_opengl3/android; встроенный Java-оверлей (DEX в памяти): кнопка FX и свайп тремя пальцами.\n"
                + "Vulkan-слой и Stage 4 (расширенный depth heuristic / TBDR-профилирование) в этой сборке не активированы.";
        TextView guideView = makeText(guide, 12.5f, COLOR_TEXT, false);
        LinearLayout.LayoutParams glp = matchWrap(10);
        card.addView(guideView, glp);
    }

    // ---------------------------------------------------------------------
    // Status detection
    // ---------------------------------------------------------------------

    private boolean hasStorageAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                == PackageManager.PERMISSION_GRANTED;
    }

    private void updateStorageStatus() {
        if (statusStorageValue == null) return;
        boolean access = hasStorageAccess();
        statusStorageValue.setText(access ? "✅ доступен" : "⚠ ограничен");
        statusStorageValue.setTextColor(access ? COLOR_SUCCESS : COLOR_WARNING);
    }

    private void refreshStatus() {
        if (statusSummary == null) return;
        statusSummary.setText("Проверяю root, Zygisk и модуль…");
        statusSummary.setTextColor(COLOR_TEXT_DIM);
        io.execute(new Runnable() {
            @Override
            public void run() {
                boolean root = RootShell.isRootAvailable();
                String rootManager = "";
                String zygiskDetail = "";
                int zygisk = -1;
                boolean installed = false;
                boolean disabled = false;
                boolean removing = false;
                String moduleVersion = "";
                if (root) {
                    RootShell.Result rm = RootShell.run(
                            "if command -v magisk >/dev/null 2>&1; then "
                                    + "printf 'Magisk '; magisk -v 2>/dev/null | head -n 1; "
                                    + "elif [ -x /data/adb/ksu/bin/ksud ]; then "
                                    + "printf 'KernelSU '; /data/adb/ksu/bin/ksud -V 2>/dev/null | head -n 1; "
                                    + "elif command -v ksud >/dev/null 2>&1; then "
                                    + "printf 'KernelSU '; ksud -V 2>/dev/null | head -n 1; "
                                    + "elif command -v apd >/dev/null 2>&1; then "
                                    + "printf 'APatch '; apd -V 2>/dev/null | head -n 1; "
                                    + "else echo 'root (менеджер неизвестен)'; fi");
                    rootManager = rm.trimmed().replace('\n', ' ').replace('\r', ' ').trim();
                    if (rootManager.isEmpty()) rootManager = "root (менеджер неизвестен)";

                    // Zygisk can be built into Magisk or provided by Zygisk Next
                    // (required on KernelSU and APatch).
                    RootShell.Result z = RootShell.run(
                            "echo \"builtin:$(if command -v magisk >/dev/null 2>&1; then "
                                    + "magisk --sqlite \"SELECT value FROM settings WHERE key='zygisk'\" "
                                    + "2>/dev/null | tail -n 1 | tr -d '\\r\\n'; fi)\"; "
                                    + "for d in /data/adb/modules/zygisksu /data/adb/modules/rezygisk "
                                    + "/data/adb/modules/zygisk_next; do "
                                    + "if [ -d \"$d\" ]; then "
                                    + "st=active; [ -f \"$d/disable\" ] && st=disabled; "
                                    + "[ -f \"$d/remove\" ] && st=remove; "
                                    + "ver=$(grep -m1 '^version=' \"$d/module.prop\" 2>/dev/null "
                                    + "| cut -d= -f2- | tr -d '\\r\\n'); "
                                    + "echo \"next:$st:$ver\"; break; fi; done");
                    String builtinZygisk = "";
                    String nextState = "";
                    String nextVersion = "";
                    for (String line : z.output.split("\\r?\\n")) {
                        String t = line.trim();
                        if (t.startsWith("builtin:")) {
                            builtinZygisk = t.substring("builtin:".length()).trim();
                        } else if (t.startsWith("next:")) {
                            String[] parts = t.split(":", 3);
                            if (parts.length >= 2) nextState = parts[1].trim();
                            if (parts.length >= 3) nextVersion = parts[2].trim();
                        }
                    }
                    if ("active".equals(nextState)) {
                        zygisk = 1;
                        zygiskDetail = "Zygisk Next" + (nextVersion.isEmpty() ? "" : " " + nextVersion);
                    } else if ("disabled".equals(nextState) || "remove".equals(nextState)) {
                        zygisk = 0;
                        zygiskDetail = "Zygisk Next " + ("disabled".equals(nextState) ? "отключён" : "помечен на удаление");
                    } else if ("1".equals(builtinZygisk)) {
                        zygisk = 1;
                        zygiskDetail = "встроенный Zygisk (Magisk)";
                    } else if ("0".equals(builtinZygisk)) {
                        zygisk = 0;
                        zygiskDetail = "выключен в Magisk";
                    } else if (rootManager.startsWith("KernelSU") || rootManager.startsWith("APatch")) {
                        zygisk = 0;
                        zygiskDetail = "Zygisk Next не установлен";
                    }

                    RootShell.Result mr = RootShell.run(
                            "if [ -d " + ModuleAssets.MODULE_DIR + " ]; then echo INSTALLED; else echo MISSING; fi; "
                                    + "[ -f " + ModuleAssets.MODULE_DIR + "/disable ] && echo DISABLED; "
                                    + "[ -f " + ModuleAssets.MODULE_DIR + "/remove ] && echo REMOVING; "
                                    + "[ -f " + ModuleAssets.MODULE_DIR + "/module.prop ] && grep -m1 '^version=' "
                                    + ModuleAssets.MODULE_DIR + "/module.prop 2>/dev/null; true");
                    String[] lines = mr.output.split("\\r?\\n");
                    for (String line : lines) {
                        String t = line.trim();
                        if (t.equals("INSTALLED")) installed = true;
                        else if (t.equals("DISABLED")) disabled = true;
                        else if (t.equals("REMOVING")) removing = true;
                        else if (t.startsWith("version=")) moduleVersion = t.substring("version=".length()).trim();
                    }
                }
                final boolean fRoot = root;
                final String fRootManager = rootManager;
                final String fZygiskDetail = zygiskDetail;
                final int fZygisk = zygisk;
                final boolean fInstalled = installed;
                final boolean fDisabled = disabled;
                final boolean fRemoving = removing;
                final String fVersion = moduleVersion;
                main.post(new Runnable() {
                    @Override
                    public void run() {
                        applyStatus(fRoot, fRootManager, fZygisk, fZygiskDetail, fInstalled, fDisabled, fRemoving, fVersion);
                    }
                });
            }
        });
    }

    private void applyStatus(boolean root, String rootManager, int zygisk, String zygiskDetail,
                             boolean installed, boolean disabled, boolean removing, String moduleVersion) {
        rootAvailable = root;
        moduleInstalled = installed;
        moduleDisabled = disabled;
        zygiskState = zygisk;

        statusRootValue.setText(root ? "✅ доступен" : "❌ не обнаружен");
        statusRootValue.setTextColor(root ? COLOR_SUCCESS : COLOR_DANGER);
        if (root && rootManager != null && !rootManager.isEmpty()) {
            statusRootManagerValue.setText(rootManager);
            statusRootManagerValue.setTextColor(COLOR_SUCCESS);
        } else if (root) {
            statusRootManagerValue.setText("❓ не определён");
            statusRootManagerValue.setTextColor(COLOR_WARNING);
        } else {
            statusRootManagerValue.setText("—");
            statusRootManagerValue.setTextColor(COLOR_TEXT_DIM);
        }

        if (!root) {
            statusZygiskValue.setText("—");
            statusZygiskValue.setTextColor(COLOR_TEXT_DIM);
            statusModuleValue.setText("—");
            statusModuleValue.setTextColor(COLOR_TEXT_DIM);
            statusSummary.setText("Root не обнаружен: доступны экспорт модуля/библиотеки и развёртывание шейдеров. "
                    + "Для автоматической Zygisk-инъекции нужен root (Magisk + Zygisk либо KernelSU/APatch + Zygisk Next).");
            statusSummary.setTextColor(COLOR_WARNING);
            return;
        }

        if (zygisk == 1) {
            statusZygiskValue.setText("✅ включён");
            statusZygiskValue.setTextColor(COLOR_SUCCESS);
        } else if (zygisk == 0) {
            statusZygiskValue.setText("❌ выключен");
            statusZygiskValue.setTextColor(COLOR_DANGER);
        } else {
            statusZygiskValue.setText("❓ не определён");
            statusZygiskValue.setTextColor(COLOR_WARNING);
        }

        if (!installed) {
            statusModuleValue.setText("⬇ не установлен");
            statusModuleValue.setTextColor(COLOR_WARNING);
        } else if (removing) {
            statusModuleValue.setText("⚠ помечен на удаление");
            statusModuleValue.setTextColor(COLOR_WARNING);
        } else if (disabled) {
            statusModuleValue.setText("⚠ отключён");
            statusModuleValue.setTextColor(COLOR_WARNING);
        } else {
            String text = "✅ установлен";
            if (!moduleVersion.isEmpty()) text += " (" + moduleVersion + ")";
            statusModuleValue.setText(text);
            statusModuleValue.setTextColor(COLOR_SUCCESS);
        }

        StringBuilder sb = new StringBuilder();
        if (!installed) {
            sb.append("Установите Zygisk-модуль кнопкой ниже, затем перезагрузите устройство.");
        } else if (disabled || removing) {
            sb.append("Модуль отключён или помечен на удаление. Нажмите «Установить / обновить», затем перезагрузите устройство.");
        } else if (zygisk == 0) {
            if (zygiskDetail != null && zygiskDetail.contains("не установлен")) {
                sb.append("Модуль установлен, но Zygisk Next не найден. Установите и включите Zygisk Next (KernelSU/APatch) либо включите Zygisk в Magisk и перезагрузите устройство.");
            } else {
                sb.append("Модуль установлен, но Zygisk выключен (")
                        .append(zygiskDetail == null || zygiskDetail.isEmpty() ? "проверьте настройки" : zygiskDetail)
                        .append("). Включите Zygisk и перезагрузите устройство.");
            }
        } else if (zygisk == 1) {
            sb.append("Всё готово: выберите игры в списке и запустите их. После установки или обновления модуля нужна перезагрузка.");
        } else {
            sb.append("Модуль установлен. Убедитесь, что Zygisk включён (Magisk → Настройки → Zygisk либо Zygisk Next), и перезагрузите устройство после установки.");
        }
        if (rootManager != null && !rootManager.isEmpty()) sb.append(" Root: ").append(rootManager).append('.');
        if (zygiskDetail != null && !zygiskDetail.isEmpty()) sb.append(" Zygisk: ").append(zygiskDetail).append('.');
        statusSummary.setText(sb.toString());
        statusSummary.setTextColor(COLOR_TEXT_DIM);
    }

    // ---------------------------------------------------------------------
    // Actions
    // ---------------------------------------------------------------------

    private void setBusy(boolean value, String message) {
        busy = value;
        btnInstallModule.setEnabled(!value);
        btnExtractShaders.setEnabled(!value);
        btnExportModule.setEnabled(!value);
        btnExportLib.setEnabled(!value);
        btnRefresh.setEnabled(!value);
        float alpha = value ? 0.55f : 1.0f;
        btnInstallModule.setAlpha(alpha);
        btnExtractShaders.setAlpha(alpha);
        btnExportModule.setAlpha(alpha);
        btnExportLib.setAlpha(alpha);
        btnRefresh.setAlpha(alpha);
        if (value && message != null) setActionResult(message, COLOR_ACCENT);
    }

    private void setActionResult(String text, int color) {
        if (actionResult == null) return;
        actionResult.setText(text);
        actionResult.setTextColor(color);
    }

    private void showInfoDialog(String title, String message) {
        new AlertDialog.Builder(this)
                .setTitle(title)
                .setMessage(message)
                .setPositiveButton("ОК", null)
                .show();
    }

    private void showLogDialog(String title, String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(COLOR_TEXT);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextIsSelectable(true);
        tv.setPadding(dp(16f), dp(12f), dp(16f), dp(12f));
        ScrollView sv = new ScrollView(this);
        sv.addView(tv);
        new AlertDialog.Builder(this)
                .setTitle(title)
                .setView(sv)
                .setPositiveButton("Закрыть", null)
                .show();
    }

    private void confirmInstallModule() {
        if (busy) return;
        if (!rootAvailable) {
            // Re-check once: root may have been granted after the last refresh.
            io.execute(new Runnable() {
                @Override
                public void run() {
                    final boolean root = RootShell.isRootAvailable();
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            if (!root) {
                                showInfoDialog("Нужен root",
                                        "Установка Zygisk-модуля требует root-доступа (Magisk / KernelSU / APatch).\n\n"
                                                + "Без root используйте экспорт libreshade_android.so и патч APK / wrap.sh — "
                                                + "инструкция в карточке «Шейдеры и инструкция».");
                                refreshStatus();
                            } else {
                                rootAvailable = true;
                                confirmInstallModule();
                            }
                        }
                    });
                }
            });
            return;
        }
        new AlertDialog.Builder(this)
                .setTitle("Установить Zygisk-модуль?")
                .setMessage("Модуль будет распакован в " + ModuleAssets.MODULE_DIR + " (с заменой существующей версии).\n\n"
                        + "Текущий список целей (" + selectedTargets.size() + ") будет записан в targets.conf. "
                        + "После установки перезагрузите устройство.")
                .setPositiveButton("Установить", new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface dialog, int which) {
                        doInstallModule();
                    }
                })
                .setNegativeButton("Отмена", null)
                .show();
    }

    private void doInstallModule() {
        if (busy) return;
        setBusy(true, "Установка Zygisk-модуля…");
        io.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    if (!RootShell.isRootAvailable()) throw new IllegalStateException("Root недоступен");
                    File stage = ModuleAssets.extractModuleToCache(MainActivity.this);
                    File targetsFile = new File(getFilesDir(), "targets.conf");
                    ModuleAssets.writeTargetsFile(targetsFile, selectedTargets);
                    String dir = ModuleAssets.MODULE_DIR;
                    String qStage = RootShell.quote(stage.getAbsolutePath());
                    String qTargets = RootShell.quote(targetsFile.getAbsolutePath());

                    RootShell.Result r = RootShell.run("rm -rf " + dir + " /data/adb/modules_update/" + ModuleAssets.MODULE_ID);
                    if (!r.ok()) throw new IllegalStateException("rm: " + r.trimmed());

                    r = RootShell.run("mkdir -p " + dir + " && cp -R " + qStage + "/. " + dir + "/");
                    if (!r.ok()) throw new IllegalStateException("copy: " + r.trimmed());

                    r = RootShell.run("cp " + qTargets + " " + dir + "/targets.conf && chown -R 0:0 " + dir
                            + " && chmod -R 755 " + dir
                            + " && rm -f " + dir + "/disable " + dir + "/remove"
                            + "; chcon -R u:object_r:system_file:s0 " + dir + " 2>/dev/null || true");
                    if (!r.ok()) throw new IllegalStateException("setup: " + r.trimmed());

                    RootShell.Result verify = RootShell.run("test -f " + dir + "/module.prop && test -f "
                            + dir + "/zygisk/arm64-v8a.so && test -f " + dir + "/reshade_assets.pack && echo OK");
                    if (!verify.trimmed().contains("OK")) {
                        throw new IllegalStateException("проверка установки не прошла: " + verify.trimmed());
                    }

                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("✅ Модуль установлен в " + ModuleAssets.MODULE_DIR
                                    + ". Перезагрузите устройство для активации Zygisk-модуля.", COLOR_SUCCESS);
                            showInfoDialog("Модуль установлен",
                                    "Zygisk-модуль ReShade Android установлен/обновлён.\n\n"
                                            + "Перезагрузите устройство, чтобы Zygisk загрузил новую версию. "
                                            + "После перезагрузки отметьте игры в списке и запускайте их.\n\n"
                                            + "Сохранено целей: " + selectedTargets.size() + ".");
                            refreshStatus();
                        }
                    });
                } catch (final Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("❌ Ошибка установки модуля: " + t.getMessage(), COLOR_DANGER);
                            showInfoDialog("Ошибка установки", String.valueOf(t.getMessage()));
                        }
                    });
                }
            }
        });
    }

    private void extractShadersClicked() {
        if (!hasStorageAccess()) {
            pendingExtract = true;
            new AlertDialog.Builder(this)
                    .setTitle("Нужен доступ к /sdcard")
                    .setMessage("Чтобы развернуть шейдеры в /sdcard/ReShade, Managerу нужно разрешение "
                            + "«Доступ ко всем файлам» (Android 11+) или доступ к памяти (Android 10). "
                            + "Для Zygisk-инъекции это разрешение не требуется — модуль сам доставляет шейдеры игре.")
                    .setPositiveButton("Разрешить", new DialogInterface.OnClickListener() {
                        @Override
                        public void onClick(DialogInterface dialog, int which) {
                            requestStorageAccess();
                        }
                    })
                    .setNegativeButton("Отмена", new DialogInterface.OnClickListener() {
                        @Override
                        public void onClick(DialogInterface dialog, int which) {
                            pendingExtract = false;
                        }
                    })
                    .show();
            return;
        }
        extractShadersNow();
    }

    private void requestStorageAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName()));
                startActivity(intent);
            } catch (Throwable t) {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                } catch (Throwable ignored) {
                    Toast.makeText(this, "Не удалось открыть настройки разрешений", Toast.LENGTH_LONG).show();
                }
            }
        } else {
            requestPermissions(new String[]{Manifest.permission.WRITE_EXTERNAL_STORAGE}, REQ_STORAGE_LEGACY);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_STORAGE_LEGACY) {
            boolean granted = grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED;
            updateStorageStatus();
            if (granted && pendingExtract) {
                pendingExtract = false;
                extractShadersNow();
            } else if (!granted) {
                pendingExtract = false;
                Toast.makeText(this, "Разрешение не выдано", Toast.LENGTH_SHORT).show();
            }
        }
    }

    private void extractShadersNow() {
        if (busy) return;
        setBusy(true, "Разворачиваю шейдеры и текстуры в /sdcard/ReShade…");
        io.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    File root = new File(Environment.getExternalStorageDirectory(), "ReShade");
                    final int count = ModuleAssets.extractShadersTo(MainActivity.this, root);
                    final String path = root.getAbsolutePath();
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            updateStorageStatus();
                            shaderPathValue.setText("Папка шейдеров: " + path + " (" + count + " файлов + reshade.ini)");
                            shaderPathValue.setTextColor(COLOR_SUCCESS);
                            setActionResult("✅ Шейдеры и текстуры развёрнуты: " + path
                                    + " (" + count + " файлов, reshade.ini создан, если отсутствовал).", COLOR_SUCCESS);
                        }
                    });
                } catch (final Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("❌ Не удалось развернуть шейдеры: " + t.getMessage(), COLOR_DANGER);
                        }
                    });
                }
            }
        });
    }

    private void exportModuleClicked() {
        if (busy) return;
        setBusy(true, "Сохраняю модуль в Download/ReShadeAndroid…");
        io.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    final String path = ModuleAssets.exportModuleZipToDownloads(MainActivity.this);
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("✅ Zygisk-модуль сохранён: " + path, COLOR_SUCCESS);
                            showInfoDialog("Модуль экспортирован",
                                    "Файл сохранён:\n/storage/emulated/0/" + path + "\n\n"
                                            + "Установите его через Magisk → Модули → Установить из хранилища "
                                            + "(или «Установить / обновить» в Managerе с root).");
                        }
                    });
                } catch (final Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("❌ Не удалось экспортировать модуль: " + t.getMessage(), COLOR_DANGER);
                        }
                    });
                }
            }
        });
    }

    private void exportLibraryClicked() {
        if (busy) return;
        setBusy(true, "Сохраняю libreshade_android.so в Download/ReShadeAndroid…");
        io.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    final String path = ModuleAssets.exportNativeLibraryToDownloads(MainActivity.this);
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("✅ libreshade_android.so сохранён: " + path, COLOR_SUCCESS);
                            showInfoDialog("Библиотека экспортирована",
                                    "Файл сохранён:\n/storage/emulated/0/" + path + "\n\n"
                                            + "Для не-root инъекции: lib/arm64-v8a/libreshade_android.so + "
                                            + "System.loadLibrary(\"reshade_android\") в патченном APK либо LD_PRELOAD через wrap.sh. "
                                            + "Не забудьте переподписать APK.");
                        }
                    });
                } catch (final Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setBusy(false, null);
                            setActionResult("❌ Не удалось экспортировать библиотеку: " + t.getMessage(), COLOR_DANGER);
                        }
                    });
                }
            }
        });
    }

    private void showLogs() {
        if (busy) return;
        setActionResult("Читаю logcat (ReShadeAndroid)…", COLOR_ACCENT);
        io.execute(new Runnable() {
            @Override
            public void run() {
                String log;
                if (!RootShell.isRootAvailable()) {
                    log = "Для чтения системного logcat нужен root. Без root смотрите логи через ПК: "
                            + "adb logcat -s ReShadeAndroid";
                } else {
                    RootShell.Result r = RootShell.run("logcat -d -t 600 -s ReShadeAndroid 2>&1");
                    log = r.trimmed();
                    if (log.isEmpty()) {
                        log = "(лог пуст: приложение ещё не запускалось с модулем, либо logcat очищен)";
                    }
                    if (log.length() > 20000) {
                        log = log.substring(log.length() - 20000);
                    }
                }
                final String finalLog = log;
                main.post(new Runnable() {
                    @Override
                    public void run() {
                        setActionResult("Лог ReShade прочитан.", COLOR_ACCENT);
                        showLogDialog("Лог ReShade (logcat)", finalLog);
                    }
                });
            }
        });
    }

    // ---------------------------------------------------------------------
    // Games list / targets.conf
    // ---------------------------------------------------------------------

    private static final class AppEntry {
        final String packageName;
        final String label;
        final String version;
        final Drawable icon;

        AppEntry(String packageName, String label, String version, Drawable icon) {
            this.packageName = packageName;
            this.label = label;
            this.version = version;
            this.icon = icon;
        }
    }

    private void loadApplications() {
        if (gamesContainer == null || gamesContainerHint == null) return;
        gamesContainerHint.setText("Сканирование установленных приложений…");
        io.execute(new Runnable() {
            @Override
            public void run() {
                final List<AppEntry> apps = new ArrayList<>();
                try {
                    PackageManager pm = getPackageManager();
                    Intent launcher = new Intent(Intent.ACTION_MAIN);
                    launcher.addCategory(Intent.CATEGORY_LAUNCHER);
                    List<ResolveInfo> resolved = pm.queryIntentActivities(launcher, 0);
                    Set<String> seen = new HashSet<>();
                    for (ResolveInfo ri : resolved) {
                        if (ri == null || ri.activityInfo == null || ri.activityInfo.applicationInfo == null) continue;
                        ApplicationInfo ai = ri.activityInfo.applicationInfo;
                        String pkg = ai.packageName;
                        if (pkg == null || pkg.equals(getPackageName())) continue;
                        if (!seen.add(pkg)) continue;
                        String label;
                        try {
                            CharSequence cs = pm.getApplicationLabel(ai);
                            label = cs == null ? pkg : cs.toString();
                        } catch (Throwable t) {
                            label = pkg;
                        }
                        if (TextUtils.isEmpty(label)) label = pkg;
                        String version = "";
                        try {
                            String vn = pm.getPackageInfo(pkg, 0).versionName;
                            if (vn != null) version = vn;
                        } catch (Throwable ignored) {
                        }
                        Drawable icon = null;
                        try {
                            icon = pm.getApplicationIcon(ai);
                        } catch (Throwable ignored) {
                        }
                        apps.add(new AppEntry(pkg, label, version, icon));
                    }
                    Collections.sort(apps, new Comparator<AppEntry>() {
                        @Override
                        public int compare(AppEntry a, AppEntry b) {
                            return a.label.compareToIgnoreCase(b.label);
                        }
                    });
                } catch (Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            gamesContainerHint.setText("Ошибка сканирования приложений: " + t.getMessage());
                            gamesContainerHint.setTextColor(COLOR_DANGER);
                        }
                    });
                    return;
                }
                main.post(new Runnable() {
                    @Override
                    public void run() {
                        renderApplications(apps);
                    }
                });
            }
        });
    }

    private void renderApplications(List<AppEntry> apps) {
        scannedAppCount = apps.size();
        gamesContainer.removeAllViews();
        if (apps.isEmpty()) {
            TextView empty = makeText("Приложения с иконкой запуска не найдены.", 13f, COLOR_TEXT_DIM, false);
            gamesContainer.addView(empty);
        } else {
            for (int i = 0; i < apps.size(); ++i) {
                gamesContainer.addView(buildAppRow(apps.get(i)));
                if (i + 1 < apps.size()) {
                    View divider = new View(this);
                    divider.setBackgroundColor(COLOR_STROKE);
                    LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(0.7f)));
                    dlp.topMargin = dp(4f);
                    dlp.bottomMargin = dp(4f);
                    gamesContainer.addView(divider, dlp);
                }
            }
        }
        updateGamesCount();
    }

    private View buildAppRow(final AppEntry app) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(7f), 0, dp(7f));

        ImageView iconView = new ImageView(this);
        if (app.icon != null) iconView.setImageDrawable(app.icon);
        int iconSize = dp(42f);
        row.addView(iconView, new LinearLayout.LayoutParams(iconSize, iconSize));

        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tlp.leftMargin = dp(11f);
        tlp.rightMargin = dp(8f);
        row.addView(texts, tlp);

        TextView name = makeText(app.label, 14.5f, COLOR_TEXT, true);
        name.setMaxLines(2);
        name.setEllipsize(TextUtils.TruncateAt.END);
        texts.addView(name);
        String meta = app.packageName + (app.version.isEmpty() ? "" : " • v" + app.version);
        TextView metaView = makeText(meta, 11.5f, COLOR_TEXT_DIM, false);
        metaView.setMaxLines(2);
        metaView.setEllipsize(TextUtils.TruncateAt.END);
        texts.addView(metaView);

        Switch toggle = new Switch(this);
        toggle.setChecked(selectedTargets.contains(app.packageName));
        toggle.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton buttonView, boolean isChecked) {
                if (isChecked) selectedTargets.add(app.packageName);
                else selectedTargets.remove(app.packageName);
                persistTargets();
            }
        });
        row.addView(toggle, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return row;
    }

    private void updateGamesCount() {
        if (gamesCount == null) return;
        if (scannedAppCount <= 0) {
            gamesCount.setText("Сканирование…");
        } else {
            gamesCount.setText("Найдено приложений: " + scannedAppCount + " • выбрано: " + selectedTargets.size());
        }
    }

    private void persistTargets() {
        updateGamesCount();
        prefs.edit().putStringSet(PREF_TARGETS, new HashSet<>(selectedTargets)).apply();
        final Set<String> snapshot = new LinkedHashSet<>(selectedTargets);
        final boolean tryRoot = rootAvailable && moduleInstalled;
        io.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    File targetsFile = new File(getFilesDir(), "targets.conf");
                    ModuleAssets.writeTargetsFile(targetsFile, snapshot);
                    if (tryRoot) {
                        RootShell.Result r = RootShell.run("cp " + RootShell.quote(targetsFile.getAbsolutePath())
                                + " " + ModuleAssets.MODULE_DIR + "/targets.conf && chmod 644 "
                                + ModuleAssets.MODULE_DIR + "/targets.conf");
                        if (!r.ok() && !r.timedOut) {
                            final String error = r.trimmed();
                            main.post(new Runnable() {
                                @Override
                                public void run() {
                                    setActionResult("⚠ Не удалось обновить targets.conf: " + error, COLOR_WARNING);
                                }
                            });
                        }
                    }
                } catch (final Throwable t) {
                    main.post(new Runnable() {
                        @Override
                        public void run() {
                            setActionResult("⚠ Не удалось сохранить targets.conf: " + t.getMessage(), COLOR_WARNING);
                        }
                    });
                }
            }
        });
    }
}
