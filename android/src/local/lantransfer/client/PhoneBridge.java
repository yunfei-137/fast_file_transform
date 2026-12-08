package local.lantransfer.client;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ContentResolver;
import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.webkit.CookieManager;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

final class PhoneBridge {
    private static final int TEXT_LIMIT = 32 * 1024;
    private static final long CLIP_LIMIT = 128L * 1024 * 1024;
    private final TransferActivity activity;
    private final ClipboardManager clipboard;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final HashMap<String, Entry> entries = new HashMap<>();
    private final HashMap<String, String> tokens = new HashMap<>();
    private final ClipboardManager.OnPrimaryClipChangedListener listener = this::clipboardChanged;
    private String origin, pendingText, applied, lastSeenText;
    private Uri pendingFile, lastSeenFile;
    private String revision = "0";
    private Uri tree, workerTree;
    private boolean running, busy, sync, destroyed, writable;

    private final Runnable tick = new Runnable() {
        @Override public void run() {
            if (!running || destroyed) return;
            if (!busy && origin != null) {
                String target = origin;
                String cookie = CookieManager.getInstance().getCookie(target + "/");
                if (cookie != null) {
                    busy = true;
                    Uri directory = tree;
                    boolean canWrite = writable;
                    boolean enabled = sync;
                    String outbound = pendingText;
                    pendingText = null;
                    Uri file = pendingFile;
                    pendingFile = null;
                    String previous = revision;
                    worker.execute(() -> poll(target, cookie, directory, canWrite, enabled, outbound, file, previous));
                }
            }
            main.postDelayed(this, 1100);
        }
    };

    private static final class Entry {
        final Uri uri;
        final long size;
        final boolean directory;
        Entry(Uri uri, long size, boolean directory) { this.uri = uri; this.size = size; this.directory = directory; }
    }

    PhoneBridge(TransferActivity activity) {
        this.activity = activity;
        clipboard = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
        clipboard.addPrimaryClipChangedListener(listener);
    }

    void host(String value) {
        if (value == null ? origin == null : value.equals(origin)) return;
        origin = value;
        revision = "0";
        pendingText = null;
        pendingFile = null;
        lastSeenFile = null;
        applied = null;
        lastSeenText = null;
    }

    void folder(Uri value, boolean canWrite) { tree = value; writable = value != null && canWrite; }
    void sync(boolean value) {
        sync = value;
        pendingText = null;
        pendingFile = null;
        lastSeenFile = null;
        applied = null;
        revision = "0";
    }
    void resume() { running = true; main.removeCallbacks(tick); main.post(tick); }
    void captureFocusedClipboard() { clipboardChanged(); }
    void pause() { running = false; main.removeCallbacks(tick); pendingText = null; pendingFile = null; lastSeenText = applied; }
    void close() { pause(); destroyed = true; clipboard.removePrimaryClipChangedListener(listener); worker.shutdownNow(); }

    private void clipboardChanged() {
        if (!sync || !running || origin == null || !activity.hasWindowFocus()) return;
        try {
            ClipData data = clipboard.getPrimaryClip();
            if (data == null || data.getItemCount() == 0) return;
            Uri uri = data.getItemAt(0).getUri();
            if (uri != null && "content".equals(uri.getScheme())) {
                if (data.getItemCount() == 1 && !uri.equals(lastSeenFile) &&
                    !(activity.getPackageName() + ".clipboard").equals(uri.getAuthority())) {
                    pendingFile = uri;
                    pendingText = null;
                    lastSeenFile = uri;
                }
                return;
            }
            CharSequence plain = data.getItemAt(0).getText();
            if (plain == null || plain.length() > TEXT_LIMIT) return;
            String text = plain.toString();
            if (text.equals(applied) || text.equals(lastSeenText) || text.getBytes(StandardCharsets.UTF_8).length > TEXT_LIMIT) return;
            lastSeenText = text;
            applied = null;
            pendingFile = null;
            lastSeenFile = null;
            pendingText = text;
        } catch (SecurityException ignored) { }
    }

    private void poll(String target, String cookie, Uri directory, boolean canWrite, boolean enabled, String outbound, Uri file, String previous) {
        try {
            if (directory == null ? workerTree != null : !directory.equals(workerTree)) {
                workerTree = directory;
                entries.clear();
                tokens.clear();
            }
            var heartbeat = open(target, cookie, "next", false);
            heartbeat.setRequestProperty("X-Mobile-Browse", directory == null ? "0" : "1");
            heartbeat.setRequestProperty("X-Mobile-Write", canWrite ? "1" : "0");
            heartbeat.setRequestProperty("X-Mobile-Clipboard", enabled ? "1" : "0");
            String task;
            try { task = heartbeat.getResponseCode() == 200 ? read(heartbeat, 256) : ""; }
            finally { heartbeat.disconnect(); }
            if (enabled) {
                try {
                    if (file != null) postDocument(target, cookie, file, true, null);
                    syncClipboard(target, cookie, outbound, previous);
                    pullClipboardFile(target, cookie, previous);
                }
                catch (IOException ignored) {
                    if (file != null) main.post(() -> activity.showShareNotice("剪贴板文件无法读取或超过 128 MiB。"));
                }
            }
            if (!task.isEmpty() && directory != null) serve(target, cookie, directory, canWrite, task);
        } catch (Exception ignored) {
            main.post(() -> { if (target.equals(origin)) revision = "0"; });
        } finally { main.post(() -> busy = false); }
    }

    private void pullClipboardFile(String target, String cookie, String previous) throws IOException {
        var incoming = open(target, cookie, "file-clipboard", false);
        incoming.setRequestProperty("X-Clipboard-Revision", previous);
        try {
            if (incoming.getResponseCode() != 200) return;
            String fresh = incoming.getHeaderField("X-Clipboard-Revision");
            File file = savePayload(incoming, CLIP_LIMIT);
            main.post(() -> {
                if (!sync || !running || !target.equals(origin) || fresh == null || !activity.hasWindowFocus()) { file.delete(); return; }
                clipboard.setPrimaryClip(ClipData.newUri(activity.getContentResolver(), "近传文件", ClipboardFiles.uri(activity, file)));
                revision = fresh;
            });
        } finally { incoming.disconnect(); }
    }

    private File savePayload(HttpURLConnection source, long limit) throws IOException {
        String encoded = source.getHeaderField("X-Mobile-Name");
        String name = encoded == null ? null : Uri.decode(encoded);
        long bytes = source.getContentLengthLong();
        if (bytes < 0 || bytes > limit || !ClipboardFiles.safeName(name)) throw new IOException("Invalid file metadata");
        File file = ClipboardFiles.create(activity, name);
        try (var input = source.getInputStream(); var output = new FileOutputStream(file)) {
            copyExact(input, output, bytes);
            return file;
        } catch (IOException error) { file.delete(); throw error; }
    }

    private void postDocument(String target, String cookie, Uri uri, boolean clipboardFile, String folder) throws IOException {
        String name = null;
        long size = -1;
        try (var metadata = activity.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE}, null, null, null)) {
            if (metadata != null && metadata.moveToFirst()) {
                name = metadata.getString(0);
                if (!metadata.isNull(1)) size = metadata.getLong(1);
            }
        } catch (SecurityException error) { throw new IOException("File permission unavailable", error); }
        if (!ClipboardFiles.safeName(name) || size < 0 || size > (clipboardFile ? CLIP_LIMIT : 64L * 1024 * 1024 * 1024)) throw new IOException("File metadata unavailable");
        String pathname = clipboardFile ? "/api/mobile/file-clipboard" : "/api/upload";
        var request = openPath(target, cookie, pathname, true);
        request.setRequestProperty(clipboardFile ? "X-Mobile-Name" : "X-File-Name", Uri.encode(name));
        if (!clipboardFile) {
            request.setRequestProperty("Content-Type", "application/octet-stream");
            if (folder != null) request.setRequestProperty("X-Target-Folder", folder);
        }
        request.setFixedLengthStreamingMode(size);
        try (var input = activity.getContentResolver().openInputStream(uri)) {
            if (input == null) throw new IOException("File unavailable");
            try (var output = request.getOutputStream()) { copyExact(input, output, size); }
            if (request.getResponseCode() != (clipboardFile ? 200 : 201)) throw new IOException("File rejected");
        } finally { request.disconnect(); }
    }

    void drop(ClipData data, String folder, Runnable finished) {
        String target = origin;
        if (target == null) { finished.run(); return; }
        String cookie = CookieManager.getInstance().getCookie(target + "/");
        if (cookie == null) { finished.run(); return; }
        worker.execute(() -> {
            int sent = 0, failed = 0;
            try {
                for (int i = 0; i < Math.min(16, data.getItemCount()); i++) {
                    Uri uri = data.getItemAt(i).getUri();
                    if (uri == null || !"content".equals(uri.getScheme())) { failed++; continue; }
                    try { postDocument(target, cookie, uri, false, folder); sent++; }
                    catch (Exception ignored) { failed++; }
                }
            } finally {
                String message = "已发送 " + sent + " 个拖入的文件" + (failed > 0 ? "，未完成 " + failed + " 个" : "");
                main.post(() -> { finished.run(); activity.showShareNotice(message); });
            }
        });
    }

    private static void copyExact(InputStream input, OutputStream output, long size) throws IOException {
        byte[] buffer = new byte[256 * 1024];
        long left = size;
        while (left > 0) {
            int count = input.read(buffer, 0, (int)Math.min(buffer.length, left));
            if (count < 0) throw new IOException("Incomplete file");
            output.write(buffer, 0, count);
            left -= count;
        }
    }

    private void syncClipboard(String target, String cookie, String outbound, String previous) throws IOException {
        if (outbound != null) {
            var update = open(target, cookie, "clipboard", true);
            byte[] bytes = outbound.getBytes(StandardCharsets.UTF_8);
            update.setRequestProperty("X-Sync-Text", "1");
            update.setFixedLengthStreamingMode(bytes.length);
            try {
                try (var output = update.getOutputStream()) { output.write(bytes); }
                if (update.getResponseCode() != 200) throw new IOException("Clipboard unavailable");
            } finally { update.disconnect(); }
        }
        var incoming = open(target, cookie, "clipboard", false);
        incoming.setRequestProperty("X-Clipboard-Revision", previous);
        try {
            if (incoming.getResponseCode() != 200) return;
            String fresh = incoming.getHeaderField("X-Clipboard-Revision");
            String text = read(incoming, TEXT_LIMIT);
            main.post(() -> {
                if (!sync || !running || !target.equals(origin) || fresh == null || !activity.hasWindowFocus()) return;
                revision = fresh;
                applied = text;
                lastSeenText = text;
                clipboard.setPrimaryClip(ClipData.newPlainText("近传", text));
            });
        } finally { incoming.disconnect(); }
    }

    private void serve(String target, String cookie, Uri directory, boolean canWrite, String task) throws IOException {
        String[] parts = task.split(" ");
        if (parts.length != 3 || !parts[0].matches("[0-9a-f]{32}")) return;
        try {
            Entry entry = parts[2].equals("root") ?
                new Entry(DocumentsContract.buildDocumentUriUsingTree(directory, DocumentsContract.getTreeDocumentId(directory)), 0, true)
                : entries.get(parts[2]);
            if (entry == null) throw new IOException("Unknown document");
            if (parts[1].equals("list") && entry.directory) {
                byte[] list = list(directory, entry.uri).getBytes(StandardCharsets.UTF_8);
                send(target, cookie, parts[0], new ByteArrayInputStream(list), list.length);
            } else if (parts[1].equals("put") && entry.directory && canWrite) {
                importDocument(target, cookie, parts[0], directory, entry.uri);
                send(target, cookie, parts[0], new ByteArrayInputStream(new byte[0]), 0);
            } else if (parts[1].equals("file") && !entry.directory && entry.size >= 0) {
                try (var stream = activity.getContentResolver().openInputStream(entry.uri)) {
                    if (stream == null) throw new IOException("File provider unavailable");
                    send(target, cookie, parts[0], stream, entry.size);
                }
            } else { throw new IOException("Unsupported document"); }
        } catch (Exception failure) {
            send(target, cookie, parts[0], null, 0);
        }
    }

    private void importDocument(String target, String cookie, String job, Uri tree, Uri parent) throws IOException {
        var payload = open(target, cookie, "payload", false);
        payload.setRequestProperty("X-Mobile-Job", job);
        File file;
        try {
            if (payload.getResponseCode() != 200) throw new IOException("Transfer was canceled");
            file = savePayload(payload, 64L * 1024 * 1024 * 1024);
        } finally { payload.disconnect(); }
        Uri created = null;
        var resolver = activity.getContentResolver();
        String name = file.getName();
        try {
            var children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getDocumentId(parent));
            try (var rows = resolver.query(children, new String[]{DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
                if (rows == null) throw new IOException("Folder unavailable");
                while (rows.moveToNext()) if (name.equalsIgnoreCase(rows.getString(0))) throw new IOException("Name already exists");
            }
            long length = file.length();
            created = DocumentsContract.createDocument(resolver, parent, ClipboardFiles.mime(name), name);
            if (created == null) throw new IOException("Folder is read-only");
            if (!name.equals(displayName(created))) {
                var renamed = DocumentsContract.renameDocument(resolver, created, name);
                if (renamed != null) created = renamed;
                if (!name.equals(displayName(created))) throw new IOException("Provider changed the file name");
            }
            try (var input = new java.io.FileInputStream(file); var output = resolver.openOutputStream(created, "w")) {
                if (output == null) throw new IOException("Cannot write file");
                copyExact(input, output, length);
            }
        } catch (Exception error) {
            if (created != null) try { DocumentsContract.deleteDocument(resolver, created); } catch (Exception ignored) { }
            throw new IOException(error);
        } finally { file.delete(); }
    }

    private String displayName(Uri document) throws IOException {
        try (var rows = activity.getContentResolver().query(document, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (rows == null || !rows.moveToFirst()) throw new IOException("File metadata unavailable");
            return rows.getString(0);
        }
    }

    private String list(Uri tree, Uri parent) throws IOException {
        ContentResolver resolver = activity.getContentResolver();
        var children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getDocumentId(parent));
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                            DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE};
        var result = new StringBuilder();
        try (var rows = resolver.query(children, columns, null, null, null)) {
            if (rows == null) throw new IOException("Folder unavailable");
            int count = 0;
            while (count < 1000 && rows.moveToNext()) {
                String id = rows.getString(0), name = rows.getString(1);
                if (id == null || name == null || name.isEmpty() || name.length() > 255) continue;
                var uri = DocumentsContract.buildDocumentUriUsingTree(tree, id);
                boolean folder = DocumentsContract.Document.MIME_TYPE_DIR.equals(rows.getString(2));
                long bytes = rows.isNull(3) ? -1 : rows.getLong(3);
                String key = tokens.get(id);
                if (key == null) {
                    if (tokens.size() >= 20000) throw new IOException("Refresh the shared folder to continue");
                    key = UUID.randomUUID().toString().replace("-", "");
                    tokens.put(id, key);
                }
                entries.put(key, new Entry(uri, bytes, folder));
                String row = (folder ? "D" : "F") + '\t' + bytes + '\t' + key + '\t' + Uri.encode(name) + '\n';
                if (result.length() + row.length() > 510 * 1024) break;
                result.append(row);
                count++;
            }
        }
        return result.toString();
    }

    private static HttpURLConnection open(String base, String cookie, String action, boolean post) throws IOException {
        return openPath(base, cookie, "/api/mobile/" + action, post);
    }

    private static HttpURLConnection openPath(String base, String cookie, String path, boolean post) throws IOException {
        var connection = (HttpURLConnection) new URL(base + path).openConnection(Proxy.NO_PROXY);
        connection.setInstanceFollowRedirects(false);
        connection.setConnectTimeout(2300);
        connection.setReadTimeout(10000);
        connection.setRequestProperty("Cookie", cookie);
        if (post) { connection.setRequestMethod("POST"); connection.setDoOutput(true); }
        return connection;
    }

    private static void send(String base, String cookie, String job, InputStream input, long length) throws IOException {
        var response = open(base, cookie, "reply", true);
        response.setRequestProperty("X-Mobile-Job", job);
        if (input == null) response.setRequestProperty("X-Mobile-Failed", "1");
        response.setFixedLengthStreamingMode(length);
        try {
            try (var output = response.getOutputStream()) {
                if (input != null) {
                    copyExact(input, output, length);
                }
            }
            if (response.getResponseCode() != 200) throw new IOException("Host did not receive the response");
        } finally { response.disconnect(); }
    }

    private static String read(HttpURLConnection connection, int limit) throws IOException {
        try (var stream = connection.getInputStream()) {
            byte[] bytes = new byte[limit + 1];
            int size = 0;
            while (size < bytes.length) {
                int count = stream.read(bytes, size, bytes.length - size);
                if (count < 0) break;
                size += count;
            }
            if (size > limit) throw new IOException("Response too large");
            return new String(bytes, 0, size, StandardCharsets.UTF_8);
        }
    }
}
