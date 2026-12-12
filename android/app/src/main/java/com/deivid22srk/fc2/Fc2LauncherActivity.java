package com.deivid22srk.fc2;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.CompoundButton;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/* Start screen: pick the folder that holds the Far Cry 2 install (the one with
 * bin/ and Data_Win32/), check that it is the build this port was recompiled
 * from, set the port options, press Play. The folder is passed to the native
 * side as argv[1]; touch options are written to port/save/touch.cfg.
 *
 * The whole screen is built in code on purpose: the APK carries no AndroidX
 * and no layout resources, so the UI is framework views plus a handful of
 * GradientDrawable/RippleDrawable shapes, and nothing here can drift out of
 * sync with an XML file. */
public class Fc2LauncherActivity extends Activity {
    private static final int REQ_FOLDER = 1, REQ_PERM = 2, REQ_DRIVER = 3, REQ_SAVE_LOGS = 4;

    /* The recompilation uses fixed addresses: it only works with this build.
     * farcry2.exe 1.0.0.1 (GOG "Fortune's Edition" / retail DVD), Ubisoft,
     * 28,296 bytes. Its only job is to register game callbacks with Dunia.dll
     * and call Dunia!RunGame. */
    private static final long EXE_SIZE = 28296L;
    private static final String EXE_SHA1 = "9067fa4fa28c1f5ab4458dd464eca54ff4b9914d";
    /* Dunia.dll is the engine and the bulk of the recompiled code. */
    private static final long DUNIA_SIZE = 19412104L;
    private static final String DUNIA_SHA1 = "3905709d89d75b1e1928c94685e70b22b25843fa";

    /* Charcoal, dust and burnt orange: a restrained Far Cry 2 palette. */
    private static final int BG_TOP = 0xFF12130F, BG_BOT = 0xFF060706;
    private static final int CARD = 0xF0161814, CARD_LINE = 0x39796F58;
    private static final int TEXT = 0xFFF2EFE5, MUTED = 0xFFB4B09F, DIM = 0xFF827D6F;
    private static final int RED = 0xFFF0A13A, RED_DK = 0xFFAA501B;
    private static final int GREEN = 0xFF57D98A, AMBER = 0xFFFFB86B;

    private SharedPreferences prefs;
    private TextView folderText, folderStatus, buildStatus, statusLine;
    private View playButton;
    private LinearLayout driverList;           /* the GPU-driver rows, rebuilt on demand */
    private TextView driverStatus, panvkButton, importDriverButton;
    private ProgressBar driverProgress;
    private volatile boolean driverBusy;
    private String driverOperationText;
    private FrameLayout homeScreen, settingsScreen;
    private final Map<String, CompoundButton> toggles = new LinkedHashMap<>();
    private final Map<String, byte[]> diagnosticFiles = new LinkedHashMap<>();
    private final TextView[] logChips = new TextView[3];
    private int logLevel = 1;
    private boolean pendingPick, pendingPlay;  /* continue once the storage prompt is answered */
    private boolean sawUnreadable;             /* last checkFolder() hit a permission wall */
    private boolean askedAllFiles;

    private Typeface black, medium, regular;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        prefs = getSharedPreferences("launcher", MODE_PRIVATE);
        Fc2Activity.saveLastExit(this, prefs.getString("folder", null));
        black = Typeface.create("sans-serif-black", Typeface.NORMAL);
        medium = Typeface.create("sans-serif-medium", Typeface.NORMAL);
        regular = Typeface.create("sans-serif", Typeface.NORMAL);
        showInTheDark();
        /* "loglevel" replaced the two old checkboxes; keep whatever a previous
         * install had chosen. */
        if (prefs.contains("loglevel")) logLevel = prefs.getInt("loglevel", 1);
        else logLevel = prefs.getBoolean("logoff", false) ? 0 : prefs.getBoolean("debuglog", false) ? 2 : 1;
        buildUi();
        refreshFolder();
    }

    /* Full screen, but the system bars stay usable: the content is padded by
     * the insets instead of being hidden under a notch. */
    private void showInTheDark() {
        Window w = getWindow();
        w.setStatusBarColor(BG_TOP);
        w.setNavigationBarColor(BG_BOT);
        w.getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (prefs != null) Fc2Activity.saveLastExit(this, prefs.getString("folder", null));
        refreshFolder();
    }

    @Override
    public void onBackPressed() {
        if (settingsScreen != null && settingsScreen.getVisibility() == View.VISIBLE) {
            showScreen(false);
            return;
        }
        super.onBackPressed();
    }

    // ---- small helpers ------------------------------------------------------

    private int dp(float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private TextView tv(String s, float sp, int color, Typeface tf) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        t.setTypeface(tf);
        t.setIncludeFontPadding(false);
        return t;
    }

    /* rounded rectangle, optionally with a hairline border */
    private GradientDrawable shape(int fill, float radius, int strokeColor, float strokeDp) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(radius));
        if (strokeColor != 0) g.setStroke(Math.max(1, dp(strokeDp)), strokeColor);
        return g;
    }

    private GradientDrawable gradient(int from, int to, float radius) {
        GradientDrawable g = new GradientDrawable(GradientDrawable.Orientation.TL_BR, new int[]{from, to});
        g.setCornerRadius(dp(radius));
        return g;
    }

    /* every tappable surface gets the same soft ripple */
    private Drawable press(Drawable base) {
        return new RippleDrawable(ColorStateList.valueOf(0x33FFFFFF), base, null);
    }

    private void tap(View v, Runnable r) {
        v.setClickable(true);
        v.setFocusable(true);
        v.setOnClickListener(x -> r.run());
    }

    private TextView button(String label, boolean primary) {
        TextView t = tv(label, 15, TEXT, medium);
        t.setGravity(Gravity.CENTER);
        t.setLetterSpacing(0.06f);
        if (primary) {
            t.setBackground(press(gradient(RED, RED_DK, 10)));
            t.setElevation(dp(8));
            t.setTextSize(17);
        } else {
            t.setBackground(press(shape(0x1AFFFFFF, 12, CARD_LINE, 1f)));
        }
        return t;
    }

    private LinearLayout card() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setBackground(shape(CARD, 14, CARD_LINE, 1f));
        int p = dp(16);
        c.setPadding(p, dp(14), p, dp(14));
        return c;
    }

    private void sectionTitle(LinearLayout parent, String s) {
        TextView t = tv(s, 10, RED, medium);
        t.setLetterSpacing(0.18f);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(10);
        parent.addView(t, lp);
    }

    private void divider(LinearLayout parent) {
        View v = new View(this);
        v.setBackgroundColor(0x12FFFFFF);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1);
        lp.topMargin = dp(12);
        lp.bottomMargin = dp(12);
        parent.addView(v, lp);
    }

    private CompoundButton toggle(LinearLayout parent, String key, String title, String sub, boolean def) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.addView(tv(title, 15, TEXT, medium));
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        slp.topMargin = dp(3);
        TextView s = tv(sub, 11, MUTED, regular);
        s.setLineSpacing(dp(1), 1f);
        col.addView(s, slp);
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Switch sw = new Switch(this);
        sw.setChecked(prefs.getBoolean(key, def));
        sw.setThumbTintList(new ColorStateList(new int[][]{
                new int[]{android.R.attr.state_checked}, new int[]{}}, new int[]{RED, 0xFFB6BDCB}));
        sw.setTrackTintList(new ColorStateList(new int[][]{
                new int[]{android.R.attr.state_checked}, new int[]{}}, new int[]{0x66F0A13A, 0x33FFFFFF}));
        sw.setOnCheckedChangeListener((b, on) -> prefs.edit().putBoolean(key, on).apply());
        row.addView(sw, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = dp(4);
        rlp.bottomMargin = dp(4);
        parent.addView(row, rlp);
        toggles.put(key, sw);
        return sw;
    }

    private boolean on(String key) {
        CompoundButton b = toggles.get(key);
        return b != null && b.isChecked();
    }

    // ---- screen -------------------------------------------------------------

    private void buildUi() {
        FrameLayout root = new FrameLayout(this);
        root.setBackground(new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{BG_TOP, BG_BOT}));
        glow(root, RED, 520, 520, Gravity.TOP | Gravity.END, -140, -180);
        glow(root, 0xFF2C6BD8, 460, 460, Gravity.BOTTOM | Gravity.START, -160, 120);

        homeScreen = new FrameLayout(this);
        homeScreen.addView(buildHome());
        root.addView(homeScreen, match());

        settingsScreen = new FrameLayout(this);
        settingsScreen.addView(buildSettings());
        settingsScreen.setVisibility(View.GONE);
        root.addView(settingsScreen, match());

        View credit = brandFooter();
        FrameLayout.LayoutParams clp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.END);
        clp.setMargins(0, 0, dp(18), dp(14));
        root.addView(credit, clp);

        root.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });

        setContentView(root);
    }

    /* a soft colour wash in a corner, so the black is not flat */
    private void glow(FrameLayout root, int color, int w, int h, int gravity, int dx, int dy) {
        View v = new View(this);
        GradientDrawable g = new GradientDrawable();
        g.setShape(GradientDrawable.OVAL);
        g.setGradientType(GradientDrawable.RADIAL_GRADIENT);
        g.setGradientRadius(dp(w) / 2f);
        g.setColors(new int[]{(color & 0x00FFFFFF) | 0x2E000000, color & 0x00FFFFFF});
        v.setBackground(g);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(dp(w), dp(h), gravity);
        lp.leftMargin = dp(dx);
        lp.topMargin = dp(dy);
        root.addView(v, lp);
    }

    private FrameLayout.LayoutParams match() {
        return new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
    }

    private View buildHome() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(24), dp(18), dp(24), dp(64));

        LinearLayout hero = card();
        hero.setBackground(gradient(0xFF25241D, 0xFF11120F, 14));
        TextView kicker = tv("DUNIA ENGINE   /   ANDROID PORT", 10, RED, medium);
        kicker.setLetterSpacing(0.17f);
        hero.addView(kicker);

        TextView title = tv("FAR CRY 2", 42, TEXT, black);
        title.setLetterSpacing(0.015f);
        LinearLayout.LayoutParams titleLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        titleLp.topMargin = dp(5);
        hero.addView(title, titleLp);

        TextView sub = tv("A África espera. Prepare o jogo e siga para a missão.", 13, MUTED, regular);
        sub.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        subLp.topMargin = dp(4);
        hero.addView(sub, subLp);

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams actionsLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        actionsLp.topMargin = dp(16);
        hero.addView(actions, actionsLp);

        playButton = button("JOGAR", true);
        tap(playButton, this::play);
        LinearLayout.LayoutParams playLp = new LinearLayout.LayoutParams(0, dp(48), 1f);
        playLp.rightMargin = dp(8);
        actions.addView(playButton, playLp);

        TextView cfg = button("CONFIGURAÇÕES", false);
        tap(cfg, () -> showScreen(true));
        actions.addView(cfg, new LinearLayout.LayoutParams(0, dp(48), 1f));

        statusLine = tv("", 11, MUTED, regular);
        LinearLayout.LayoutParams statusLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        statusLp.topMargin = dp(12);
        hero.addView(statusLine, statusLp);
        content.addView(hero, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout install = card();
        LinearLayout.LayoutParams installLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        installLp.topMargin = dp(12);
        content.addView(install, installLp);
        sectionTitle(install, "INSTALAÇÃO DO JOGO");

        folderText = tv("", 13, TEXT, medium);
        folderText.setMaxLines(2);
        folderText.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
        folderText.setLineSpacing(dp(2), 1f);
        install.addView(folderText);

        folderStatus = tv("", 12, MUTED, medium);
        LinearLayout.LayoutParams fsl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        fsl.topMargin = dp(8);
        install.addView(folderStatus, fsl);

        buildStatus = tv("", 10, DIM, regular);
        buildStatus.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams bsl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        bsl.topMargin = dp(6);
        install.addView(buildStatus, bsl);

        TextView pick = button("ESCOLHER PASTA DO JOGO", false);
        tap(pick, () -> {
            if (hasStorage()) openPicker();
            else { pendingPick = true; requestStorage(); }
        });
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(44));
        plp.topMargin = dp(12);
        install.addView(pick, plp);

        TextView note = tv("Requer a instalação completa: bin/ e Data_Win32/.", 10, DIM, regular);
        LinearLayout.LayoutParams noteLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        noteLp.topMargin = dp(7);
        install.addView(note, noteLp);
        scroll.addView(content, new ScrollView.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return scroll;
    }

    private View buildSettings() {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(30), dp(18), dp(30), dp(74));

        /* header */
        LinearLayout head = new LinearLayout(this);
        head.setOrientation(LinearLayout.HORIZONTAL);
        head.setGravity(Gravity.CENTER_VERTICAL);

        TextView back = tv("‹", 26, TEXT, medium);
        back.setGravity(Gravity.CENTER);
        back.setBackground(press(shape(0x1AFFFFFF, 12, CARD_LINE, 1f)));
        tap(back, () -> showScreen(false));
        head.addView(back, new LinearLayout.LayoutParams(dp(44), dp(44)));

        TextView title = tv("CONFIGURAÇÕES", 20, TEXT, black);
        title.setLetterSpacing(0.10f);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tlp.leftMargin = dp(14);
        head.addView(title, tlp);

        TextView reset = tv("RESTAURAR PADRÕES", 10, MUTED, medium);
        reset.setLetterSpacing(0.14f);
        reset.setPadding(dp(12), dp(10), dp(12), dp(10));
        reset.setBackground(press(shape(0x1AFFFFFF, 10, CARD_LINE, 1f)));
        tap(reset, this::resetDefaults);
        head.addView(reset);

        col.addView(head);

        LinearLayout cards = new LinearLayout(this);
        cards.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams cclp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        cclp.topMargin = dp(18);
        col.addView(cards, cclp);

        /* left card: controls */
        LinearLayout left = card();
        sectionTitle(left, "CONTROLES");
        toggle(left, "touch", "Controles de toque", "Camada de toque sobre o jogo: direcional, botões e câmera.", true);
        divider(left);
        toggle(left, "hudctx", "HUD contextual", "Menus: navegação e confirmação; jogo: controles de ação.", true);
        divider(left);
        toggle(left, "nintendo", "Layout Nintendo", "Troca A/B e X/Y (para quem vem do Switch).", false);
        divider(left);
        toggle(left, "skipOpening", "Pular abertura automaticamente",
                "Acelera os filmes iniciais até o menu; desativado por padrão.", false);

        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        llp.rightMargin = dp(12);
        cards.addView(left, llp);

        /* right card: video + diagnostics */
        LinearLayout right = card();
        sectionTitle(right, "VÍDEO E DIAGNÓSTICO");
        toggle(right, "vsync", "Sincronia vertical", "Limita o framerate ao do display. Desligue para medir o teto.", true);
        divider(right);

        TextView l1 = tv("Nível de log", 15, TEXT, medium);
        right.addView(l1);
        TextView l2 = tv("Debug grava muito e pesa no framerate — use só para diagnosticar.", 11, MUTED, regular);
        l2.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams l2p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        l2p.topMargin = dp(3);
        right.addView(l2, l2p);

        LinearLayout seg = new LinearLayout(this);
        seg.setOrientation(LinearLayout.HORIZONTAL);
        seg.setBackground(shape(0x1AFFFFFF, 10, CARD_LINE, 1f));
        seg.setPadding(dp(4), dp(4), dp(4), dp(4));
        String[] names = {"DESLIGADO", "NORMAL", "DEBUG"};
        for (int i = 0; i < names.length; i++) {
            final int level = i;
            TextView chip = tv(names[i], 10, MUTED, medium);
            chip.setGravity(Gravity.CENTER);
            chip.setLetterSpacing(0.10f);
            tap(chip, () -> setLogLevel(level));
            LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(0, dp(34), 1f);
            seg.addView(chip, clp);
            logChips[i] = chip;
        }
        LinearLayout.LayoutParams segp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        segp.topMargin = dp(12);
        right.addView(seg, segp);
        paintLogChips();

        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        rlp.leftMargin = dp(12);
        cards.addView(right, rlp);

        /* full width card: which Vulkan driver the game runs on */
        LinearLayout drv = card();
        sectionTitle(drv, "DRIVER DE GPU");
        drv.addView(tv("Vulkan", 15, TEXT, medium));
        TextView dsub = tv("Use o driver do sistema como padrão. Em GPUs Mali, importe PanVK; em Adreno, "
                + "use Turnip. O pacote PanVK para Android usa o carregador adrenotools e requer arm64.", 11, MUTED, regular);
        dsub.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams dsubp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        dsubp.topMargin = dp(3);
        drv.addView(dsub, dsubp);

        driverList = new LinearLayout(this);
        driverList.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        dlp.topMargin = dp(8);
        drv.addView(driverList, dlp);

        panvkButton = tv("BAIXAR PANVK PARA MALI", 11, TEXT, medium);
        panvkButton.setLetterSpacing(0.10f);
        panvkButton.setGravity(Gravity.CENTER);
        panvkButton.setBackground(press(gradient(0xFF45402D, 0xFF25231B, 10)));
        tap(panvkButton, this::downloadPanvk);
        LinearLayout.LayoutParams pvlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        pvlp.topMargin = dp(10);
        drv.addView(panvkButton, pvlp);

        importDriverButton = tv("IMPORTAR DRIVER VULKAN (.ZIP)", 11, TEXT, medium);
        importDriverButton.setLetterSpacing(0.10f);
        importDriverButton.setGravity(Gravity.CENTER);
        importDriverButton.setBackground(press(shape(0x1AFFFFFF, 10, CARD_LINE, 1f)));
        tap(importDriverButton, this::importDriver);
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(42));
        ilp.topMargin = dp(8);
        drv.addView(importDriverButton, ilp);

        driverStatus = tv("Driver selecionado: sistema do aparelho", 10, MUTED, regular);
        LinearLayout.LayoutParams driverStatusLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        driverStatusLp.topMargin = dp(9);
        drv.addView(driverStatus, driverStatusLp);
        driverProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        driverProgress.setIndeterminate(true);
        driverProgress.setProgressTintList(ColorStateList.valueOf(RED));
        driverProgress.setVisibility(View.GONE);
        LinearLayout.LayoutParams progressLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(3));
        progressLp.topMargin = dp(8);
        drv.addView(driverProgress, progressLp);
        refreshDriverOperationUi();

        LinearLayout.LayoutParams drvp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        drvp.topMargin = dp(12);
        col.addView(drv, drvp);

        LinearLayout diag = card();
        sectionTitle(diag, "SALVAR LOGS PARA DIAGNÓSTICO");
        TextView diagText = tv("Depois de reproduzir o crash, volte ao launcher e salve o ZIP. "
                + "Inclui log do jogo, motivo do encerramento e dados básicos do aparelho. "
                + "Ative DEBUG antes de jogar para registrar mais detalhes.", 11, MUTED, regular);
        diagText.setLineSpacing(dp(2), 1f);
        diag.addView(diagText);
        TextView saveLogs = button("SALVAR DIAGNÓSTICO (.ZIP)", false);
        LinearLayout.LayoutParams saveLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(44));
        saveLp.topMargin = dp(12);
        diag.addView(saveLogs, saveLp);
        tap(saveLogs, this::saveDiagnostics);
        LinearLayout.LayoutParams diagLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        diagLp.topMargin = dp(12);
        col.addView(diag, diagLp);

        ScrollView sv = new ScrollView(this);
        sv.setVerticalScrollBarEnabled(false);
        sv.setFillViewport(true);
        /* wrap_content height, or the column would be pinned to the viewport and
         * the cards would be clipped instead of scrolling on a short screen */
        sv.addView(col, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        refreshDrivers();
        return sv;
    }

    private void setLogLevel(int level) {
        logLevel = level;
        prefs.edit().putInt("loglevel", level).apply();
        paintLogChips();
    }

    private void paintLogChips() {
        for (int i = 0; i < logChips.length; i++) {
            if (logChips[i] == null) continue;
            boolean on = i == logLevel;
            logChips[i].setBackground(on ? gradient(RED, RED_DK, 8) : shape(0x00000000, 8, 0, 0f));
            logChips[i].setTextColor(on ? 0xFF17130E : MUTED);
        }
    }

    private void resetDefaults() {
        prefs.edit().putBoolean("touch", true).putBoolean("hudctx", true)
                .putBoolean("nintendo", false).putBoolean("vsync", true)
                .putBoolean("skipOpening", false).putInt("loglevel", 1).apply();
        for (Map.Entry<String, CompoundButton> e : toggles.entrySet()) {
            String k = e.getKey();
            boolean def = k.equals("touch") || k.equals("vsync") || k.equals("hudctx");
            e.getValue().setChecked(def);
        }
        logLevel = 1;
        paintLogChips();
        Toast.makeText(this, "Padrões restaurados", Toast.LENGTH_SHORT).show();
    }

    private void showScreen(boolean settings) {
        View in = settings ? settingsScreen : homeScreen;
        View out = settings ? homeScreen : settingsScreen;
        if (in.getVisibility() == View.VISIBLE) return;
        in.setAlpha(0f);
        in.setTranslationY(dp(10));
        in.setVisibility(View.VISIBLE);
        in.animate().alpha(1f).translationY(0f).setDuration(180).start();
        out.animate().alpha(0f).setDuration(120).withEndAction(() -> {
            out.setVisibility(View.GONE);
            out.setAlpha(1f);
        }).start();
    }

    private View brandFooter() {
        TextView mark = tv("Port By _flavinxs0", 11, MUTED, medium);
        mark.setLetterSpacing(0.07f);
        mark.setPadding(dp(12), dp(8), dp(12), dp(8));
        mark.setBackground(shape(0xE5191A16, 8, CARD_LINE, 1f));
        mark.setElevation(dp(3));
        return mark;
    }

    // ---- storage ------------------------------------------------------------

    /* Storage: the app targets API 29 with legacy storage, so the normal
     * "allow access to files" prompt gives the game plain file access. Only
     * if this Android ignores legacy storage and the folder still can't be
     * read is all-files access asked for (once, automatically). */
    private boolean hasStorage() {
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
                || (Build.VERSION.SDK_INT >= 30 && Environment.isExternalStorageManager());
    }

    private void requestStorage() {
        requestPermissions(new String[]{Manifest.permission.READ_EXTERNAL_STORAGE,
                Manifest.permission.WRITE_EXTERNAL_STORAGE}, REQ_PERM);
    }

    @Override
    public void onRequestPermissionsResult(int req, String[] perms, int[] res) {
        super.onRequestPermissionsResult(req, perms, res);
        if (req != REQ_PERM) return;
        boolean ok = hasStorage();
        if (ok && pendingPick) openPicker();
        if (ok && pendingPlay) play();
        pendingPick = pendingPlay = false;
        refreshFolder();
    }

    /* folder exists but its files can't be read: legacy storage was refused */
    private boolean unreadable() {
        return sawUnreadable;
    }

    private boolean hasAllFiles() {
        return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
    }

    private void requestAllFiles() {
        try {
            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
            startActivity(i);
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    private void openPicker() {
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), REQ_FOLDER);
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_SAVE_LOGS) {
            if (res != RESULT_OK || data == null || data.getData() == null) return;
            try (OutputStream raw = getContentResolver().openOutputStream(data.getData())) {
                if (raw == null) throw new IOException("Não foi possível abrir o destino.");
                try (ZipOutputStream zip = new ZipOutputStream(raw)) {
                    for (Map.Entry<String, byte[]> entry : diagnosticFiles.entrySet()) {
                        zip.putNextEntry(new ZipEntry(entry.getKey()));
                        zip.write(entry.getValue());
                        zip.closeEntry();
                    }
                }
                Toast.makeText(this, "Diagnóstico salvo. Revise o ZIP antes de compartilhar.", Toast.LENGTH_LONG).show();
            } catch (Exception e) {
                Toast.makeText(this, "Falha ao salvar diagnóstico: " + e.getMessage(), Toast.LENGTH_LONG).show();
            } finally {
                diagnosticFiles.clear();
            }
            return;
        }
        if (req == REQ_DRIVER) {
            if (res == RESULT_OK && data != null && data.getData() != null) unpackDriver(data.getData());
            return;
        }
        if (req != REQ_FOLDER || res != RESULT_OK || data == null || data.getData() == null) return;
        String path = treeToPath(data.getData());
        if (path == null) {
            folderStatus.setText("Local não é uma pasta comum; escolha no armazenamento interno ou no cartão SD.");
            folderStatus.setTextColor(AMBER);
            return;
        }
        prefs.edit().putString("folder", path).apply();
        refreshFolder();
        checkFolder(path);
        if (!askedAllFiles && !hasAllFiles() && unreadable()) {
            askedAllFiles = true;
            requestAllFiles();
        }
    }

    private void saveDiagnostics() {
        diagnosticFiles.clear();
        String game = prefs.getString("folder", null);
        if (game != null) Fc2Activity.saveLastExit(this, game);
        StringBuilder info = new StringBuilder();
        info.append("Far Cry 2 Android diagnostic bundle\n")
                .append("Created: ").append(new java.util.Date()).append('\n')
                .append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append('\n')
                .append("Android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n")
                .append("ABIs: ").append(java.util.Arrays.toString(Build.SUPPORTED_ABIS)).append('\n')
                .append("App version: ");
        try {
            info.append(getPackageManager().getPackageInfo(getPackageName(), 0).versionName);
        } catch (Exception e) {
            info.append("unknown");
        }
        info.append("\nLog level: ").append(logLevel == 0 ? "off" : logLevel == 1 ? "normal" : "debug")
                .append("\nVulkan driver selection: ").append(driverChoice())
                .append("\nLast launch attempt: ").append(prefs.getString("last_play_started", "not recorded"))
                .append("\nGame folder selected: ").append(game == null ? "no" : "yes")
                .append("\n\nThe bundle may contain runtime file paths and a native crash trace. Review before sharing.\n");
        diagnosticFiles.put("device_info.txt", info.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
        if (game != null) {
            File port = new File(game, "port");
            addDiagnosticFile("game_log.txt", new File(port, "log.txt"));
            addDiagnosticFile("last_exit.txt", new File(port, "last_exit.txt"));
            addDiagnosticFile("native_trace.bin", new File(port, "native_trace.bin"));
            addDiagnosticFile("launch_context.txt", new File(port, "launch_context.txt"));
        }
        if (diagnosticFiles.size() == 1) {
            Toast.makeText(this, "Ainda não há log do jogo. Reproduza a falha e tente novamente.", Toast.LENGTH_LONG).show();
        }
        Intent save = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        save.addCategory(Intent.CATEGORY_OPENABLE);
        save.setType("application/zip");
        save.putExtra(Intent.EXTRA_TITLE, "FarCry2-diagnostico.zip");
        startActivityForResult(save, REQ_SAVE_LOGS);
    }

    private void addDiagnosticFile(String name, File file) {
        if (!file.isFile()) return;
        try (RandomAccessFile in = new RandomAccessFile(file, "r");
             ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            final int limit = 2 * 1024 * 1024;
            long length = in.length();
            if (length <= limit) {
                byte[] buffer = new byte[8192];
                int n;
                while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
            } else {
                byte[] marker = ("\n\n[Middle of oversized diagnostic omitted; beginning and latest tail follow]\n\n")
                        .getBytes(java.nio.charset.StandardCharsets.UTF_8);
                int headBytes = (limit - marker.length) / 2;
                int tailBytes = limit - marker.length - headBytes;
                byte[] head = new byte[headBytes];
                byte[] tail = new byte[tailBytes];
                in.readFully(head);
                in.seek(length - tailBytes);
                in.readFully(tail);
                out.write(head);
                out.write(marker);
                out.write(tail);
            }
            diagnosticFiles.put(name, out.toByteArray());
        } catch (IOException e) {
            diagnosticFiles.put(name + ".error.txt", ("Could not read " + name + ": " + e)
                    .getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
    }

    /* content://...tree/primary:Games/FarCry2 -> /storage/emulated/0/Games/FarCry2 */
    private static String treeToPath(Uri tree) {
        String id;
        try { id = DocumentsContract.getTreeDocumentId(tree); } catch (Exception e) { return null; }
        int c = id.indexOf(':');
        if (c < 0) return null;
        String vol = id.substring(0, c), rel = id.substring(c + 1);
        String base = vol.equalsIgnoreCase("primary") ? Environment.getExternalStorageDirectory().getPath()
                : "/storage/" + vol;
        return rel.isEmpty() ? base : base + "/" + rel;
    }

    private static File findCi(File dir, String name) {
        File f = new File(dir, name);
        if (f.exists()) return f;
        String[] l = dir.list();
        if (l != null) for (String s : l) if (s.equalsIgnoreCase(name)) return new File(dir, s);
        return null;
    }

    /* Returns the list of problems with the folder (empty when it is ready).
     * Far Cry 2 keeps its binaries in bin/ and its assets in Data_Win32/. */
    private List<String> checkFolder(String path) {
        List<String> bad = new ArrayList<>();
        sawUnreadable = false;
        if (path == null) { bad.add("nenhuma pasta escolhida"); return bad; }
        File d = new File(path);
        if (!d.isDirectory()) { bad.add("pasta não encontrada"); return bad; }
        File data = findCi(d, "Data_Win32");
        if (data == null) bad.add("falta a pasta Data_Win32");
        else if (!data.canRead()) { bad.add("sem permissão para ler Data_Win32"); sawUnreadable = true; }
        File bin = findCi(d, "bin");
        if (bin == null) bad.add("falta a pasta bin");
        else {
            if (findCi(bin, "farcry2.exe") == null) bad.add("falta bin/farcry2.exe");
            if (findCi(bin, "Dunia.dll") == null) bad.add("falta bin/Dunia.dll");
            if (findCi(bin, "binkw32.dll") == null) bad.add("falta bin/binkw32.dll");
        }
        return bad;
    }

    private void refreshFolder() {
        if (folderText == null) return;
        String path = prefs.getString("folder", null);
        folderText.setText(path == null
                ? "Copie a pasta do jogo (a que tem bin/ e Data_Win32/) para qualquer lugar fora de "
                  + "Android/data (ex.: Armazenamento interno/Far Cry 2) e escolha aqui."
                : path);
        List<String> bad = checkFolder(path);
        boolean ready = bad.isEmpty();
        folderStatus.setText(ready ? "●  Pronto para jogar" : "●  " + String.join(" · ", bad));
        folderStatus.setTextColor(ready ? GREEN : AMBER);
        buildStatus.setText(ready ? describeBuild(findCi(new File(new File(path), "bin"), "farcry2.exe")) : "");
        playButton.setEnabled(ready);
        playButton.setAlpha(ready ? 1f : 0.45f);
        if (statusLine != null) {
            statusLine.setText(ready ? "Tudo certo. Toque em JOGAR." : "Selecione a pasta do jogo para liberar o JOGAR.");
            statusLine.setTextColor(ready ? GREEN : MUTED);
        }
    }

    /* The recompiled code is tied to one executable (and one engine DLL). Say
     * so before Play, so a different patch is caught before the first crash. */
    private String describeBuild(File exe) {
        if (exe == null) return "";
        String warn = buildWarning(exe, "farcry2.exe", EXE_SIZE, EXE_SHA1);
        if (warn != null) return warn;
        File dunia = findCi(exe.getParentFile(), "Dunia.dll");
        warn = buildWarning(dunia, "Dunia.dll", DUNIA_SIZE, DUNIA_SHA1);
        if (warn != null) return warn;
        return "farcry2.exe + Dunia.dll 1.0.0.1 · SHA-1 " + EXE_SHA1.substring(0, 12)
                + "… / " + DUNIA_SHA1.substring(0, 12) + "… — este é o build esperado.";
    }

    /* null when the file is the expected build, a warning string otherwise. */
    private String buildWarning(File f, String name, long size, String sha1) {
        if (f == null) return "Aviso: " + name + " não encontrado.";
        if (f.length() != size) {
            return "Aviso: " + name + " tem " + f.length() + " bytes; o port foi compilado para "
                    + size + " bytes (1.0.0.1). Provavelmente não vai rodar.";
        }
        String sha = sha1(f);
        if (sha == null) return "";
        if (!sha.equals(sha1)) {
            return "Aviso: " + name + " SHA-1 " + sha.substring(0, 12) + "… não é o build de origem ("
                    + sha1.substring(0, 12) + "…). Provavelmente não vai rodar.";
        }
        return null;
    }

    private static String sha1(File f) {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-1");
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            StringBuilder sb = new StringBuilder();
            for (byte b : md.digest()) sb.append(String.format("%02x", b));
            return sb.toString();
        } catch (Exception e) {
            return null;
        }
    }

    /* Ship the touch HUD artwork in the APK, then copy it to the selected
     * install folder: the native runtime opens <game>/port/icons with plain
     * file calls and cannot read Android assets directly. */
    private void installIcons(File game) {
        File dst = new File(game, "port/icons");
        dst.mkdirs();
        try {
            String[] names = getAssets().list("icons");
            if (names == null) return;
            for (String n : names) copyAsset("icons/" + n, new File(dst, n));
        } catch (Exception ignored) {
            /* no pack: the overlay falls back to plain discs */
        }
    }

    private void copyAsset(String src, File dst) {
        try {
            String[] kids = getAssets().list(src);
            if (kids != null && kids.length > 0) {   /* a folder (on/) */
                dst.mkdirs();
                for (String k : kids) copyAsset(src + "/" + k, new File(dst, k));
                return;
            }
        } catch (Exception ignored) {
            return;
        }
        try (InputStream in = getAssets().open(src); OutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[8192];
            int r;
            while ((r = in.read(buf)) > 0) out.write(buf, 0, r);
        } catch (Exception ignored) {
            /* one missing icon is not fatal */
        }
    }

    /* ---- GPU driver ------------------------------------------------- */

    /* Drivers live in the app's private storage: dlopen() from internal data is
     * allowed, dlopen() from shared storage is not, and libadrenotools needs to
     * dlopen the user's libvulkan.so. */
    private File driversDir() {
        File d = new File(getFilesDir(), "drivers");
        d.mkdirs();
        return d;
    }

    private String driverChoice() {
        return prefs.getString("driver", "system");
    }

    private String driverPath() {
        String c = driverChoice();
        if (c.isEmpty() || c.equals("system")) return "";
        File d = new File(driversDir(), c);
        return new File(d, "libvulkan.so").exists() ? d.getAbsolutePath() : "";
    }

    private java.util.List<String> installedDrivers() {
        java.util.List<String> out = new java.util.ArrayList<>();
        File[] fs = driversDir().listFiles();
        if (fs == null) return out;
        for (File f : fs)
            if (f.isDirectory() && new File(f, "libvulkan.so").exists()) out.add(f.getName());
        java.util.Collections.sort(out);
        return out;
    }

    private void refreshDrivers() {
        if (driverList == null) return;
        driverList.removeAllViews();
        driverList.addView(driverRow("system", "Sistema · driver Vulkan do aparelho", driverChoice().equals("system"), false));
        for (String n : installedDrivers()) {
            divider(driverList);
            driverList.addView(driverRow(n, driverLabel(n), driverChoice().equals(n), true));
        }
        refreshDriverOperationUi();
    }

    private String driverLabel(String key) {
        if (key == null || key.equals("system")) return "Sistema · driver Vulkan do aparelho";
        String lower = key.toLowerCase(java.util.Locale.ROOT);
        if (lower.startsWith("panvk-") || lower.contains("panvk") || lower.contains("panfrost"))
            return "PanVK (Mali) · " + key.substring(Math.min(6, key.length()));
        if (lower.startsWith("turnip-") || lower.contains("turnip") || lower.contains("freedreno"))
            return "Turnip (Adreno) · " + key.replaceFirst("(?i)^turnip-", "");
        return key;
    }

    private void refreshDriverOperationUi() {
        if (driverStatus == null) return;
        if (!driverBusy) driverStatus.setText(driverOperationText != null ? driverOperationText
                : "Ativo na próxima execução: " + driverLabel(driverChoice()));
        if (driverProgress != null) driverProgress.setVisibility(driverBusy ? View.VISIBLE : View.GONE);
        if (panvkButton != null) panvkButton.setEnabled(!driverBusy);
        if (importDriverButton != null) importDriverButton.setEnabled(!driverBusy);
    }

    private void beginDriverOperation(String message) {
        driverBusy = true;
        driverOperationText = message;
        refreshDriverOperationUi();
    }

    private void updateDriverOperation(String message) {
        runOnUiThread(() -> {
            driverOperationText = message;
            if (driverStatus != null) driverStatus.setText(message);
        });
    }

    private void finishDriverOperation(String message) {
        runOnUiThread(() -> {
            driverBusy = false;
            driverOperationText = message;
            refreshDriverOperationUi();
        });
    }

    private View driverRow(String key, String label, boolean selected, boolean removable) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(10), 0, dp(10));

        View dot = new View(this);
        dot.setBackground(selected ? dot(RED, RED) : dot(0x00000000, 0xFF655E4C));
        row.addView(dot, new LinearLayout.LayoutParams(dp(14), dp(14)));

        TextView t = tv(label, 14, selected ? TEXT : MUTED, medium);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tlp.leftMargin = dp(12);
        row.addView(t, tlp);

        if (removable) {
            TextView del = tv("REMOVER", 9, MUTED, medium);
            del.setLetterSpacing(0.12f);
            del.setPadding(dp(10), dp(6), dp(10), dp(6));
            tap(del, () -> deleteDriver(key));
            row.addView(del);
        }
        tap(row, () -> {
            driverOperationText = null;
            prefs.edit().putString("driver", key).apply();
            refreshDrivers();
        });
        return row;
    }

    private android.graphics.drawable.GradientDrawable dot(int fill, int stroke) {
        android.graphics.drawable.GradientDrawable g = new android.graphics.drawable.GradientDrawable();
        g.setShape(android.graphics.drawable.GradientDrawable.OVAL);
        g.setColor(fill);
        g.setStroke(dp(1.4f), stroke);
        return g;
    }

    private void importDriver() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES,
                new String[] { "application/zip", "application/x-zip-compressed" });
        try {
            startActivityForResult(i, REQ_DRIVER);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "Nenhum gerenciador de arquivos encontrado", Toast.LENGTH_LONG).show();
        }
    }

    private String displayName(Uri uri) {
        try (android.database.Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int i = c.getColumnIndex(android.provider.OpenableColumns.DISPLAY_NAME);
                if (i >= 0) return c.getString(i);
            }
        } catch (Exception ignored) {
        }
        String p = uri.getLastPathSegment();
        return p == null ? "driver" : p;
    }

    private static String slug(String name) {
        String n = name == null ? "driver" : name;
        if (n.toLowerCase().endsWith(".zip")) n = n.substring(0, n.length() - 4);
        n = n.replaceAll("[^A-Za-z0-9._-]", "-").replaceAll("-{2,}", "-");
        if (n.isEmpty() || n.equals(".") || n.equals("..")) n = "driver";
        return n.length() > 40 ? n.substring(0, 40) : n;
    }

    /* Accept Android Vulkan packages by their manifest and library name, not
     * by the ZIP filename. PanVK uses libvulkan_panfrost.so; Turnip builds may
     * use libvulkan_freedreno.so or libvulkan_turnip.so. */
    private interface DriverZipSource { InputStream open() throws IOException; }

    private void unpackDriver(final Uri uri) {
        final String label = displayName(uri);
        unpackDriver(label, () -> getContentResolver().openInputStream(uri));
    }

    private void unpackDriver(final File zip, final String label) {
        unpackDriver(label, () -> new FileInputStream(zip));
    }

    /* Accepts the official PanVK adrenotools package as well as user-supplied
     * driver ZIPs. The native side receives the directory containing
     * libvulkan.so; the package's companion files stay beside it. */
    private void unpackDriver(final String label, final DriverZipSource source) {
        if (!driverBusy) beginDriverOperation("Analisando pacote Vulkan…");
        else updateDriverOperation("Validando pacote e arquitetura ARM64…");
        new Thread(() -> {
            final File tmp = new File(getCacheDir(), "driver-import");
            deleteRecursive(tmp);
            tmp.mkdirs();
            String err = null;
            String installName = null;
            String successMessage = null;
            String verifiedLibraryPath = null;
            try (InputStream raw = source.open()) {
                if (raw == null) throw new IOException("não foi possível abrir o arquivo");
                try (java.util.zip.ZipInputStream z = new java.util.zip.ZipInputStream(raw)) {
                    byte[] buf = new byte[1 << 16];
                    java.util.zip.ZipEntry e;
                    int entries = 0;
                    long total = 0;
                    final long totalLimit = 256L * 1024L * 1024L;
                    final long entryLimit = 160L * 1024L * 1024L;
                    while ((e = z.getNextEntry()) != null) {
                        if (++entries > 2048) throw new IOException("ZIP contém itens demais (limite: 2048)");
                        String n = e.getName().replace('\\', '/');
                        if (n.startsWith("/") || n.matches("^[A-Za-z]:.*") || n.equals("..")
                                || n.startsWith("../") || n.contains("/../"))
                            throw new IOException("caminho inseguro no ZIP: " + n);
                        File out = new File(tmp, n);
                        String root = tmp.getCanonicalPath() + File.separator;
                        if (!out.getCanonicalPath().startsWith(root)) continue;
                        if (e.isDirectory()) { out.mkdirs(); continue; }
                        File parent = out.getParentFile();
                        if (parent != null) parent.mkdirs();
                        try (FileOutputStream fo = new FileOutputStream(out)) {
                            int r;
                            long item = 0;
                            while ((r = z.read(buf)) != -1) {
                                item += r;
                                total += r;
                                if (item > entryLimit || total > totalLimit)
                                    throw new IOException("conteúdo descompactado excede o limite de segurança");
                                fo.write(buf, 0, r);
                            }
                        }
                    }
                }

                File metaFile = findNamedFile(tmp, "meta.json", 5);
                JSONObject meta = metaFile == null ? new JSONObject() : readJsonFile(metaFile, 1024 * 1024);
                String declaredLibrary = meta.optString("libraryName", "").trim();
                int minApi = meta.optInt("minApi", 0);
                if (minApi > Build.VERSION.SDK_INT)
                    throw new IOException("este pacote requer Android API " + minApi + "; o aparelho tem API " + Build.VERSION.SDK_INT);
                File lib = findDriverLibrary(tmp, declaredLibrary, 5);
                if (lib == null) {
                    throw new IOException(declaredLibrary.isEmpty()
                            ? "ZIP sem libvulkan.so, libvulkan_panfrost.so ou biblioteca Vulkan ARM64 reconhecida"
                            : "o meta.json declara " + declaredLibrary + ", mas essa biblioteca não está no ZIP");
                }
                if (!isArm64Elf(lib)) throw new IOException("a biblioteca não é ELF64 AArch64 (arm64-v8a)");
                verifyInternalChecksum(lib, findNamedFile(tmp, "SHA256SUMS.txt", 5));
                verifiedLibraryPath = lib.getAbsolutePath();
                String facts = (declaredLibrary + " " + meta.optString("name", "") + " "
                        + meta.optString("description", "") + " " + label).toLowerCase(java.util.Locale.ROOT);
                String kind = facts.contains("panvk") || facts.contains("panfrost") ? "PanVK"
                        : facts.contains("turnip") || facts.contains("freedreno") ? "Turnip" : "Vulkan";
                String packageName = meta.optString("name", "").trim();
                if (packageName.isEmpty()) packageName = label;
                installName = slug(kind + "-" + packageName);
                successMessage = kind + " verificado (" + lib.getName() + ") e instalado. Será usado no próximo JOGAR.";
            } catch (Exception ex) {
                err = ex.getMessage() == null ? ex.toString() : ex.getMessage();
            }
            final String ferr = err;
            final String fname = installName;
            final String success = successMessage;
            final String libraryPath = verifiedLibraryPath;
            runOnUiThread(() -> {
                if (ferr != null) {
                    deleteRecursive(tmp);
                    finishDriverOperation("Falha na validação: " + ferr);
                    Toast.makeText(this, "Importação falhou: " + ferr, Toast.LENGTH_LONG).show();
                    return;
                }
                File dst = new File(driversDir(), fname);
                for (int i = 2; dst.exists(); i++) dst = new File(driversDir(), fname + "-" + i);
                File candidate = libraryPath == null ? null : new File(libraryPath);
                if (!copyTree(tmp, dst) || candidate == null || !copyFile(candidate, new File(dst, "libvulkan.so"))) {
                    deleteRecursive(dst);
                    deleteRecursive(tmp);
                    finishDriverOperation("Não foi possível copiar o driver validado para o armazenamento privado.");
                    Toast.makeText(this, "Não foi possível gravar o driver", Toast.LENGTH_LONG).show();
                    return;
                }
                deleteRecursive(tmp);
                prefs.edit().putString("driver", dst.getName()).apply();
                refreshDrivers();
                finishDriverOperation(success);
                Toast.makeText(this, success, Toast.LENGTH_LONG).show();
            });
        }).start();
    }

    private void downloadPanvk() {
        if (driverBusy) return;
        beginDriverOperation("Consultando a release PanVK…");
        new Thread(() -> {
            File zip = new File(getCacheDir(), "panvk-adrenotools.zip");
            try {
                HttpURLConnection api = (HttpURLConnection) new URL(
                        "https://api.github.com/repos/zenithblue-oss/panvk-kbase-android/releases/latest").openConnection();
                api.setConnectTimeout(15000);
                api.setReadTimeout(20000);
                api.setRequestProperty("Accept", "application/vnd.github+json");
                api.setRequestProperty("User-Agent", "FarCry2-Android-Launcher");
                JSONObject release;
                try {
                    requireHttpSuccess(api, "consulta à API do GitHub");
                    try (InputStream in = api.getInputStream()) {
                    release = new JSONObject(new String(readAll(in, 2 * 1024 * 1024),
                            java.nio.charset.StandardCharsets.UTF_8));
                    }
                } finally { api.disconnect(); }

                JSONArray assets = release.getJSONArray("assets");
                String downloadUrl = null, expected = null, assetName = null;
                for (int i = 0; i < assets.length(); i++) {
                    JSONObject asset = assets.getJSONObject(i);
                    String n = asset.optString("name", "");
                    if (n.startsWith("Mesa-PanVK-Android-") && n.endsWith("-adrenotools.zip")) {
                        downloadUrl = asset.getString("browser_download_url");
                        expected = asset.optString("digest", "");
                        assetName = n;
                        break;
                    }
                }
                if (downloadUrl == null) throw new IOException("pacote PanVK adrenotools não encontrado");
                if (!expected.startsWith("sha256:")) throw new IOException("GitHub não informou SHA-256 do pacote");

                updateDriverOperation("Baixando " + assetName + "…");
                HttpURLConnection dl = (HttpURLConnection) new URL(downloadUrl).openConnection();
                dl.setConnectTimeout(20000);
                dl.setReadTimeout(60000);
                dl.setRequestProperty("User-Agent", "FarCry2-Android-Launcher");
                MessageDigest digest = MessageDigest.getInstance("SHA-256");
                long total = 0;
                try {
                    requireHttpSuccess(dl, "download do pacote");
                    int expectedLength = dl.getContentLength();
                    try (InputStream in = dl.getInputStream(); FileOutputStream out = new FileOutputStream(zip)) {
                    byte[] buf = new byte[1 << 16];
                    int n;
                    long lastUpdate = 0;
                    while ((n = in.read(buf)) != -1) {
                        total += n;
                        if (total > 100L * 1024L * 1024L) throw new IOException("pacote excede o limite de 100 MB");
                        digest.update(buf, 0, n);
                        out.write(buf, 0, n);
                        long now = android.os.SystemClock.elapsedRealtime();
                        if (now - lastUpdate > 400) {
                            String amount = expectedLength > 0
                                    ? Math.min(100, total * 100 / expectedLength) + "%" : (total / (1024 * 1024)) + " MB";
                            updateDriverOperation("Baixando PanVK · " + amount);
                            lastUpdate = now;
                        }
                    }
                    }
                } finally { dl.disconnect(); }
                StringBuilder actual = new StringBuilder();
                for (byte b : digest.digest()) actual.append(String.format(java.util.Locale.ROOT, "%02x", b & 0xff));
                if (!expected.substring("sha256:".length()).equalsIgnoreCase(actual.toString())) {
                    throw new IOException("SHA-256 não confere; pacote descartado");
                }
                final String label = assetName;
                runOnUiThread(() -> {
                    driverOperationText = "Download verificado por SHA-256; validando a biblioteca…";
                    if (driverStatus != null) driverStatus.setText(driverOperationText);
                    unpackDriver(zip, label);
                });
            } catch (Exception e) {
                zip.delete();
                String message = e.getMessage() == null ? e.toString() : e.getMessage();
                finishDriverOperation("Download PanVK falhou: " + message);
                runOnUiThread(() -> Toast.makeText(this, "Não foi possível baixar o PanVK: "
                        + message, Toast.LENGTH_LONG).show());
            }
        }).start();
    }

    private static void requireHttpSuccess(HttpURLConnection c, String operation) throws IOException {
        int code = c.getResponseCode();
        if (code < 200 || code >= 300) {
            InputStream error = c.getErrorStream();
            String detail = "";
            if (error != null) try (InputStream in = error) {
                detail = new String(readAll(in, 2048), java.nio.charset.StandardCharsets.UTF_8).trim();
            }
            throw new IOException(operation + " retornou HTTP " + code + (detail.isEmpty() ? "" : ": " + detail));
        }
    }

    private static byte[] readAll(InputStream in, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) != -1) {
            if (out.size() + n > limit) throw new IOException("resposta muito grande");
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static File findNamedFile(File dir, String name, int depth) {
        if (name == null || name.isEmpty() || depth < 0) return null;
        File[] fs = dir.listFiles();
        if (fs == null) return null;
        for (File f : fs) if (f.isFile() && f.getName().equalsIgnoreCase(name)) return f;
        for (File f : fs) {
            if (!f.isDirectory()) continue;
            File r = findNamedFile(f, name, depth - 1);
            if (r != null) return r;
        }
        return null;
    }

    private static File findDriverLibrary(File dir, String declared, int depth) {
        if (depth < 0) return null;
        if (declared != null && !declared.trim().isEmpty()) {
            File exact = findNamedFile(dir, new File(declared.trim()).getName(), depth);
            if (exact != null) return exact;
            return null;
        }
        File[] fs = dir.listFiles();
        if (fs == null) return null;
        for (File f : fs) if (f.isFile()) {
            String n = f.getName().toLowerCase(java.util.Locale.ROOT);
            if ((n.equals("libvulkan.so") || (n.startsWith("libvulkan_") && n.endsWith(".so"))) && isArm64Elf(f)) return f;
        }
        for (File f : fs) if (f.isDirectory()) {
            File r = findDriverLibrary(f, "", depth - 1);
            if (r != null) return r;
        }
        return null;
    }

    private static JSONObject readJsonFile(File f, int limit) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return new JSONObject(new String(readAll(in, limit), java.nio.charset.StandardCharsets.UTF_8));
        } catch (org.json.JSONException e) {
            throw new IOException("meta.json inválido: " + e.getMessage());
        }
    }

    private static boolean isArm64Elf(File f) {
        byte[] h = new byte[20];
        try (InputStream in = new FileInputStream(f)) {
            int n = in.read(h);
            return n == h.length && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F'
                    && h[4] == 2 && h[5] == 1 && (h[18] & 0xff) == 0xb7 && h[19] == 0;
        } catch (IOException e) {
            return false;
        }
    }

    private static void verifyInternalChecksum(File lib, File sums) throws IOException {
        if (sums == null) return;
        String body;
        try (InputStream in = new FileInputStream(sums)) {
            body = new String(readAll(in, 1024 * 1024), java.nio.charset.StandardCharsets.UTF_8);
        }
        String expected = null;
        for (String line : body.split("\\r?\\n")) {
            String[] fields = line.trim().split("\\s+");
            if (fields.length >= 2 && new File(fields[1].replaceFirst("^\\*", "")).getName().equals(lib.getName())
                    && fields[0].matches("(?i)[0-9a-f]{64}")) { expected = fields[0]; break; }
        }
        if (expected == null) return;
        String actual = sha256(lib);
        if (!expected.equalsIgnoreCase(actual)) throw new IOException("SHA-256 interno da biblioteca não confere");
    }

    private static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) md.update(b, 0, n);
            StringBuilder result = new StringBuilder();
            for (byte x : md.digest()) result.append(String.format(java.util.Locale.ROOT, "%02x", x & 0xff));
            return result.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException("SHA-256 indisponível", e);
        }
    }

    private static boolean copyFile(File src, File dst) {
        try (InputStream in = new FileInputStream(src); OutputStream out = new FileOutputStream(dst)) {
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) out.write(b, 0, n);
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    private static boolean copyTree(File src, File dst) {
        try {
            if (src.isDirectory()) {
                dst.mkdirs();
                File[] fs = src.listFiles();
                if (fs != null) for (File f : fs) if (!copyTree(f, new File(dst, f.getName()))) return false;
                return true;
            }
            try (java.io.InputStream in = new java.io.FileInputStream(src);
                 java.io.OutputStream out = new java.io.FileOutputStream(dst)) {
                byte[] b = new byte[1 << 16];
                int n;
                while ((n = in.read(b)) > 0) out.write(b, 0, n);
            }
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    private static void deleteRecursive(File f) {
        File[] fs = f.listFiles();
        if (fs != null) for (File c : fs) deleteRecursive(c);
        f.delete();
    }

    private void deleteDriver(String name) {
        deleteRecursive(new File(driversDir(), name));
        if (driverChoice().equals(name)) prefs.edit().putString("driver", "system").apply();
        refreshDrivers();
    }

    private void play() {
        if (!hasStorage()) { pendingPlay = true; requestStorage(); return; }
        if (!checkFolder(prefs.getString("folder", null)).isEmpty()) { showScreen(false); refreshFolder(); return; }
        String folder = prefs.getString("folder", null);
        File save = new File(folder, "port/save");
        save.mkdirs();
        installIcons(new File(folder));
        /* Read the skip-cutscenes value the game saved BEFORE opening the file
         * for writing: FileOutputStream truncates it. */
        int skip = 0;
        File cfg = new File(save, "touch.cfg");
        if (cfg.exists()) {
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(cfg))) {
                String line = r.readLine();
                if (line != null) {
                    String[] p = line.trim().split(" ");
                    if (p.length >= 3) skip = Integer.parseInt(p[2]);
                }
            } catch (Exception ignored) {
                /* unreadable or old format: keep skip at 0 */
            }
        }
        try (Writer w = new OutputStreamWriter(new FileOutputStream(cfg))) {
            /* touch nintendo skip-cutscenes log-level contextual-hud skip-opening
             * (log: 0 off, 1 normal, 2 debug) */
            w.write((on("touch") ? "1" : "0") + " "
                    + (on("nintendo") ? "1" : "0") + " "
                    + skip + " "
                    + logLevel + " "
                    + (on("hudctx") ? "1" : "0") + " "
                    + (on("skipOpening") ? "1" : "0") + "\n");
            try (Writer v = new OutputStreamWriter(new FileOutputStream(new File(save, "vsync.cfg")))) {
                v.write(on("vsync") ? "1\n" : "0\n");
            }
        } catch (Exception ex) {
            folderStatus.setText("Não foi possível gravar as configurações: " + ex);
            folderStatus.setTextColor(AMBER);
            return;
        }
        String selectedDriver = driverChoice();
        String selectedDriverPath = driverPath();
        String attemptTime = new java.text.SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssXXX", java.util.Locale.US)
                .format(new java.util.Date());
        String launchContext = "Far Cry 2 Android launch attempt\n"
                + "Started: " + attemptTime + "\n"
                + "Driver choice: " + selectedDriver + "\n"
                + "Driver path: " + (selectedDriverPath.isEmpty() ? "system Vulkan" : selectedDriverPath) + "\n"
                + "Log level: " + logLevel + "\n"
                + "Touch controls: " + on("touch") + "\n"
                + "Context HUD: " + on("hudctx") + "\n"
                + "VSync: " + on("vsync") + "\n"
                + "Skip opening: " + on("skipOpening") + "\n"
                + "Skip saved cutscenes: " + skip + "\n";
        try (Writer w = new OutputStreamWriter(new FileOutputStream(new File(new File(folder, "port"), "launch_context.txt")))) {
            w.write(launchContext);
            prefs.edit().putString("last_play_started", attemptTime).apply();
        } catch (Exception ex) {
            Toast.makeText(this, "Aviso: não foi possível gravar o contexto da inicialização", Toast.LENGTH_SHORT).show();
        }
        Intent i = new Intent(this, Fc2Activity.class);
        i.putExtra("game", folder);
        i.putExtra("driver", selectedDriverPath);
        startActivity(i);
        finish();
    }
}
