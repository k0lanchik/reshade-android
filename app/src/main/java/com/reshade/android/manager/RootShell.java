package com.reshade.android.manager;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.TimeUnit;

/** Minimal root shell helper (Magisk / KernelSU / APatch compatible). */
final class RootShell {
    static final class Result {
        final int code;
        final String output;
        final boolean timedOut;

        Result(int code, String output, boolean timedOut) {
            this.code = code;
            this.output = output == null ? "" : output;
            this.timedOut = timedOut;
        }

        boolean ok() {
            return !timedOut && code == 0;
        }

        String trimmed() {
            return output.trim();
        }
    }

    private RootShell() {}

    static Result run(String command) {
        return run(command, 15000);
    }

    static Result run(String command, long timeoutMs) {
        Process process = null;
        try {
            ProcessBuilder builder = new ProcessBuilder("su", "-c", command);
            builder.redirectErrorStream(true);
            process = builder.start();
            try {
                process.getOutputStream().close();
            } catch (Throwable ignored) {
            }
            final InputStream in = process.getInputStream();
            final ByteArrayOutputStream buffer = new ByteArrayOutputStream();
            Thread reader = new Thread(new Runnable() {
                @Override
                public void run() {
                    byte[] chunk = new byte[4096];
                    try {
                        int n;
                        while ((n = in.read(chunk)) > 0) {
                            if (buffer.size() < 512 * 1024) buffer.write(chunk, 0, n);
                        }
                    } catch (Throwable ignored) {
                    }
                }
            }, "RootShellReader");
            reader.setDaemon(true);
            reader.start();

            boolean finished = process.waitFor(timeoutMs, TimeUnit.MILLISECONDS);
            if (!finished) {
                process.destroyForcibly();
                process.waitFor(1, TimeUnit.SECONDS);
                reader.join(500);
                return new Result(-1, buffer.toString("UTF-8"), true);
            }
            reader.join(1000);
            return new Result(process.exitValue(), buffer.toString("UTF-8"), false);
        } catch (Throwable t) {
            if (process != null) process.destroyForcibly();
            return new Result(-1, t.getClass().getSimpleName() + ": " + t.getMessage(), false);
        }
    }

    static boolean isRootAvailable() {
        Result result = run("id", 8000);
        return result.ok() && result.output.contains("uid=0");
    }

    static String quote(String value) {
        return "'" + value.replace("'", "'\\''") + "'";
    }
}
