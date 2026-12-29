package com.reshade.android.manager;

import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.net.Uri;
import android.os.Environment;
import android.provider.MediaStore;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipInputStream;

/** Helpers for the bundled shader database, Zygisk module zip and public exports. */
final class ModuleAssets {
    static final String MODULE_ZIP_ASSET = "ReShade-Android-Module.zip";
    static final String VERSION = "1.0.0";
    static final String MODULE_ID = "reshade_android";
    static final String MODULE_DIR = "/data/adb/modules/" + MODULE_ID;

    private ModuleAssets() {}

    static InputStream openModuleZip(Context context) throws IOException {
        return context.getAssets().open(MODULE_ZIP_ASSET);
    }

    /** Extracts every file of the module zip into a private staging directory for root installation. */
    static File extractModuleToCache(Context context) throws IOException {
        File stage = new File(context.getCacheDir(), "module_stage");
        deleteRecursive(stage);
        if (!stage.mkdirs()) throw new IOException("cannot create " + stage);
        try (ZipInputStream zis = new ZipInputStream(openModuleZip(context))) {
            ZipEntry entry;
            byte[] buffer = new byte[8192];
            while ((entry = zis.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String name = entry.getName();
                if (!isSafeRelativePath(name)) throw new IOException("unsafe zip entry: " + name);
                File out = new File(stage, name);
                File parent = out.getParentFile();
                if (parent != null && !parent.exists() && !parent.mkdirs()) {
                    throw new IOException("cannot create " + parent);
                }
                try (FileOutputStream fos = new FileOutputStream(out)) {
                    int n;
                    while ((n = zis.read(buffer)) > 0) fos.write(buffer, 0, n);
                }
            }
        }
        return stage;
    }

    static File extractModuleZipToFile(Context context) throws IOException {
        File out = new File(context.getCacheDir(), "ReShade-Android-Module.zip");
        try (InputStream in = openModuleZip(context); FileOutputStream fos = new FileOutputStream(out)) {
            copy(in, fos);
        }
        return out;
    }

    /**
     * Extracts shaders, textures and the default config from the module zip into
     * /sdcard/ReShade (or a caller supplied directory).
     */
    static int extractShadersTo(Context context, File targetRoot) throws IOException {
        if (!targetRoot.exists() && !targetRoot.mkdirs()) throw new IOException("cannot create " + targetRoot);
        File shaders = new File(targetRoot, "Shaders");
        File textures = new File(targetRoot, "Textures");
        File presets = new File(targetRoot, "Presets");
        shaders.mkdirs();
        textures.mkdirs();
        presets.mkdirs();
        String rootPrefix = targetRoot.getCanonicalPath() + File.separator;

        int count = 0;
        try (ZipInputStream zis = new ZipInputStream(openModuleZip(context))) {
            ZipEntry entry;
            byte[] buffer = new byte[8192];
            while ((entry = zis.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String name = entry.getName();
                String rel = null;
                boolean config = false;
                if (name.startsWith("reshade/")) {
                    rel = name.substring("reshade/".length());
                } else if (name.equals("reshade.ini")) {
                    config = true;
                }
                if (rel == null && !config) continue;
                File out;
                if (config) {
                    out = new File(targetRoot, "reshade.ini");
                    if (out.exists()) continue; // keep user's tweaks
                } else {
                    if (rel.isEmpty() || !isSafeRelativePath(rel)) continue;
                    out = new File(targetRoot, rel);
                    if (!rel.startsWith("Shaders/") && !rel.startsWith("Textures/")) continue;
                }
                File parent = out.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                if (!out.getCanonicalPath().startsWith(rootPrefix) && !config) {
                    throw new IOException("path traversal: " + name);
                }
                try (FileOutputStream fos = new FileOutputStream(out)) {
                    int n;
                    while ((n = zis.read(buffer)) > 0) fos.write(buffer, 0, n);
                }
                if (!config) ++count;
            }
        }
        return count;
    }

    /** Writes the module zip into the public Downloads collection via MediaStore. */
    static String exportModuleZipToDownloads(Context context) throws IOException {
        String displayName = "ReShade-Android-Module-v" + VERSION + ".zip";
        Uri uri = createDownloadUri(context, displayName, "application/zip");
        try (InputStream in = openModuleZip(context); OutputStream out = context.getContentResolver().openOutputStream(uri)) {
            if (out == null) throw new IOException("openOutputStream returned null");
            copy(in, out);
            finishDownload(context, uri);
        } catch (IOException e) {
            try {
                context.getContentResolver().delete(uri, null, null);
            } catch (Throwable ignored) {
            }
            throw e;
        }
        return downloadRelativePath(displayName);
    }

    /** Exports lib/arm64-v8a/libreshade_android.so from the manager APK into Downloads. */
    static String exportNativeLibraryToDownloads(Context context) throws IOException {
        String displayName = "libreshade_android-arm64-v8a.so";
        String apkPath = context.getApplicationInfo().sourceDir;
        ZipFile apk = new ZipFile(apkPath);
        try {
            ZipEntry entry = apk.getEntry("lib/arm64-v8a/libreshade_android.so");
            if (entry == null) {
                // Fallback for installs that extract native libraries.
                String nativeDir = context.getApplicationInfo().nativeLibraryDir;
                File extracted = new File(nativeDir, "libreshade_android.so");
                if (extracted.isFile()) {
                    Uri uri = createDownloadUri(context, displayName, "application/octet-stream");
                    try (InputStream in = new FileInputStream(extracted);
                         OutputStream out = context.getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new IOException("openOutputStream returned null");
                        copy(in, out);
                        finishDownload(context, uri);
                    }
                    return downloadRelativePath(displayName);
                }
                throw new IOException("APK не содержит lib/arm64-v8a/libreshade_android.so");
            }
            Uri uri = createDownloadUri(context, displayName, "application/octet-stream");
            try (InputStream in = apk.getInputStream(entry);
                 OutputStream out = context.getContentResolver().openOutputStream(uri)) {
                if (out == null) throw new IOException("openOutputStream returned null");
                copy(in, out);
                finishDownload(context, uri);
            } catch (IOException e) {
                try {
                    context.getContentResolver().delete(uri, null, null);
                } catch (Throwable ignored) {
                }
                throw e;
            }
        } finally {
            apk.close();
        }
        return downloadRelativePath(displayName);
    }

    static boolean moduleZipAvailable(Context context) {
        try (InputStream in = openModuleZip(context)) {
            return in.read() >= 0;
        } catch (Throwable t) {
            return false;
        }
    }

    static String readTextAsset(Context context, String assetName) throws IOException {
        try (InputStream in = context.getAssets().open(assetName);
             ByteArrayOutputStream out = new ByteArrayOutputStream()) {
            copy(in, out);
            return out.toString("UTF-8");
        }
    }

    /** Creates targets.conf with one package per line, sorted and deduplicated. */
    static void writeTargetsFile(File file, Set<String> targets) throws IOException {
        List<String> sorted = new ArrayList<>(new TreeSet<>(targets));
        StringBuilder sb = new StringBuilder();
        sb.append("# ReShade Android Zygisk targets\n");
        sb.append("# Managed by ReShade Android Manager. One package per line, 'pkg.*' or '*' allowed.\n");
        sb.append("# Changes take effect the next time a target app process starts.\n");
        for (String pkg : sorted) {
            if (pkg == null) continue;
            String clean = pkg.trim();
            if (clean.isEmpty() || clean.startsWith("#") || clean.contains("\n")) continue;
            sb.append(clean).append('\n');
        }
        try (FileOutputStream fos = new FileOutputStream(file)) {
            fos.write(sb.toString().getBytes(StandardCharsets.UTF_8));
        }
    }

    static void ensureDefaultConfig(File targetRoot) throws IOException {
        File config = new File(targetRoot, "reshade.ini");
        if (config.exists()) return;
        String defaults = "# ReShade Android configuration v1\n"
                + "global.enabled=1\n"
                + "global.show_fps=1\n"
                + "effect.Vibrance.enabled=1\n"
                + "effect.CAS.enabled=1\n";
        try (FileOutputStream fos = new FileOutputStream(config)) {
            fos.write(defaults.getBytes(StandardCharsets.UTF_8));
        }
    }

    private static Uri createDownloadUri(Context context, String displayName, String mime) throws IOException {
        ContentValues values = new ContentValues();
        values.put(MediaStore.Downloads.DISPLAY_NAME, displayName);
        values.put(MediaStore.Downloads.MIME_TYPE, mime);
        values.put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/ReShadeAndroid");
        values.put(MediaStore.Downloads.IS_PENDING, 1);
        Uri uri = context.getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
        if (uri == null) throw new IOException("MediaStore insert failed (Downloads)");
        return uri;
    }

    private static void finishDownload(Context context, Uri uri) {
        ContentValues values = new ContentValues();
        values.put(MediaStore.Downloads.IS_PENDING, 0);
        context.getContentResolver().update(uri, values, null, null);
    }

    private static String downloadRelativePath(String displayName) {
        return "Download/ReShadeAndroid/" + displayName;
    }

    private static boolean isSafeRelativePath(String name) {
        if (name == null || name.isEmpty()) return false;
        if (name.startsWith("/") || name.contains("\\")) return false;
        String[] parts = name.split("/");
        for (String part : parts) {
            if (part.isEmpty() || part.equals(".") || part.equals("..")) return false;
        }
        return true;
    }

    static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[16384];
        int n;
        while ((n = in.read(buffer)) > 0) out.write(buffer, 0, n);
        out.flush();
    }

    static void deleteRecursive(File file) {
        if (file == null || !file.exists()) return;
        if (file.isDirectory()) {
            File[] children = file.listFiles();
            if (children != null) {
                for (File child : children) deleteRecursive(child);
            }
        }
        //noinspection ResultOfMethodCallIgnored
        file.delete();
    }
}
