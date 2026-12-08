package local.lantransfer.client;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.webkit.MimeTypeMap;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.Locale;
import java.util.UUID;

public final class ClipboardFiles extends ContentProvider {
    private static final String DIRECTORY = "file-clipboard";

    static boolean safeName(String name) {
        if (name == null || name.isEmpty() || name.length() > 200 || name.equals(".") || name.equals("..") || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0) return false;
        return name.chars().noneMatch(character -> character < 32 || character == 127);
    }

    static File create(Context context, String name) throws IOException {
        if (!safeName(name)) throw new IOException("Invalid file name");
        File base = new File(context.getCacheDir(), DIRECTORY);
        File[] previous = base.listFiles();
        long expired = System.currentTimeMillis() - 24L * 60 * 60 * 1000;
        if (previous != null) for (File folder : previous) {
            if (!folder.getName().matches("[a-f0-9]{32}") || folder.lastModified() >= expired) continue;
            File[] files = folder.listFiles();
            if (files != null) for (File file : files) if (file.isFile()) file.delete();
            folder.delete();
        }
        File folder = new File(base, UUID.randomUUID().toString().replace("-", ""));
        if (!folder.mkdirs()) throw new IOException("File cache is unavailable");
        return new File(folder, name);
    }

    static Uri uri(Context context, File file) {
        return new Uri.Builder().scheme("content").authority(context.getPackageName() + ".clipboard")
            .appendPath(file.getParentFile().getName()).appendPath(file.getName()).build();
    }

    static String mime(String name) {
        int suffix = name.lastIndexOf('.');
        if (suffix < 0) return "application/octet-stream";
        String type = MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substring(suffix + 1).toLowerCase(Locale.ROOT));
        return type == null ? "application/octet-stream" : type;
    }

    private File resolve(Uri uri) throws FileNotFoundException {
        var components = uri.getPathSegments();
        if (components.size() != 2 || !components.get(0).matches("[a-f0-9]{32}") || !safeName(components.get(1))) throw new FileNotFoundException();
        File base = new File(getContext().getCacheDir(), DIRECTORY);
        File path = new File(new File(base, components.get(0)), components.get(1));
        try {
            File root = base.getCanonicalFile();
            File expected = new File(new File(root, components.get(0)), components.get(1));
            if (!path.isFile() || !path.getCanonicalFile().equals(expected)) throw new FileNotFoundException();
        } catch (IOException error) { throw new FileNotFoundException(); }
        return path;
    }

    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) {
        try { return mime(resolve(uri).getName()); }
        catch (FileNotFoundException error) { return null; }
    }
    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException();
        return ParcelFileDescriptor.open(resolve(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Cursor query(Uri uri, String[] columns, String where, String[] values, String order) {
        if (columns == null) columns = new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        var rows = new MatrixCursor(columns);
        try {
            File file = resolve(uri);
            Object[] valuesForRow = new Object[columns.length];
            for (int i = 0; i < columns.length; i++) {
                if (OpenableColumns.DISPLAY_NAME.equals(columns[i])) valuesForRow[i] = file.getName();
                else if (OpenableColumns.SIZE.equals(columns[i])) valuesForRow[i] = file.length();
            }
            rows.addRow(valuesForRow);
        } catch (FileNotFoundException ignored) { }
        return rows;
    }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String where, String[] values) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues data, String where, String[] values) { throw new UnsupportedOperationException(); }
}
