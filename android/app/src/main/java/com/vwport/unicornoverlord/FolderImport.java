// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.function.BiConsumer;

// A tree grant allows ContentResolver reads, but does not grant native fopen on a guessed path.
final class FolderImport {
    private final ContentResolver resolver;
    private final Uri tree;
    private final Map<String, Entry> entries = new LinkedHashMap<>();
    private static final class Entry {
        final Uri uri;
        final long bytes;
        Entry(Uri uri, long bytes) { this.uri = uri; this.bytes = bytes; }
    }

    FolderImport(ContentResolver resolver, Uri tree) {
        this.resolver = resolver;
        this.tree = tree;
    }

    private void scan(String id, String prefix, int depth) throws IOException {
        if (depth > 10) throw new IOException("Unexpected nested folder.");
        String[] cols = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME,
                Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE};
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        try (Cursor c = resolver.query(children, cols, null, null, null)) {
            if (c == null) throw new IOException("Cannot read this folder.");
            while (c.moveToNext()) {
                String child = c.getString(0), name = c.getString(1);
                if (name == null || name.isEmpty() || name.contains("/") || name.equals(".") || name.equals(".."))
                    throw new IOException("Invalid filename in game folder.");
                if (Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (depth != 0 || name.equals("sce_module") || name.equals("sce_sys"))
                        scan(child, prefix + name + "/", depth + 1);
                    continue;
                }
                String key = prefix + name;
                if (depth == 0) {
                    if (name.endsWith(".cpk")) key = name.substring(0, name.length() - 4) + ".CPK";
                    else if (entries.containsKey(key)) continue;
                    if (!(key.equals("eboot.bin") || key.endsWith(".CPK") || key.endsWith(".plt"))) continue;
                }
                entries.put(key, new Entry(DocumentsContract.buildDocumentUriUsingTree(tree, child),
                        c.isNull(3) ? -1 : c.getLong(3)));
            }
        }
    }

    void copy(Path dest, BiConsumer<String,Integer> progress) throws IOException {
        scan(DocumentsContract.getTreeDocumentId(tree), "", 0);
        for (String name : new String[]{"eboot.bin","sce_sys/param.sfo","Unicorn.CPK","UnicornPatch.CPK"})
            if (!entries.containsKey(name)) throw new IOException("Missing " + name + ". Select the merged folder containing eboot.bin.");
        long total = 0, done = 0;
        boolean known = true;
        for (Entry e : entries.values()) {
            total += Math.max(0, e.bytes);
            if (e.bytes < 0) known = false;
        }
        if (dest.getParent().toFile().getUsableSpace() < total + (256L << 20))
            throw new IOException("Insufficient storage to import the updated folder.");
        byte[] buf = new byte[512 * 1024];
        for (Map.Entry<String,Entry> item : entries.entrySet()) {
            Entry e = item.getValue();
            Path file = dest.resolve(item.getKey());
            Files.createDirectories(file.getParent());
            long copied = 0;
            int last = -2;
            try (InputStream in = resolver.openInputStream(e.uri);
                 OutputStream out = Files.newOutputStream(file, StandardOpenOption.CREATE_NEW)) {
                if (in == null) throw new IOException("Cannot open " + item.getKey());
                int n;
                while ((n = in.read(buf)) != -1) {
                    out.write(buf, 0, n);
                    copied += n;
                    done += n;
                    int percent = known && total > 0 ? (int)(done * 100 / total) : -1;
                    if (last != percent) progress.accept("Copying " + file.getFileName(), last = percent);
                }
            }
            if (e.bytes >= 0 && copied != e.bytes) throw new IOException("Incomplete copy of " + file.getFileName());
        }
    }
}
