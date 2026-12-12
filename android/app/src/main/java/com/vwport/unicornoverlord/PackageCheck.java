// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.function.BiConsumer;

final class PackageCheck {
    interface Reader { int read(byte[] buffer, int length, long offset) throws IOException; }
    private static MessageDigest sha() {
        try { return MessageDigest.getInstance("SHA-256"); }
        catch (java.security.NoSuchAlgorithmException e) { throw new AssertionError(e); }
    }

    private static String hex(byte[] data) {
        return String.format(java.util.Locale.ROOT, "%064x", new java.math.BigInteger(1, data));
    }

    // Match the checksummed header, never just the filename or byte count.
    private static final String[][] known = {
        {"315788a63692505f74995d97b35123270d477ebc060ecc671ab0d924b6a1c87e",
         "07f8610aaf481a39fc9c7795cfa10211e17326a52b23de3fb63b42c52cddd06d", "Emblem DLC"},
        {"1d23188316571db7ad0ad9dbd250c69190e8b866779a4e697fee954d8dfdbc1c",
         "429ec70af545710d8842d05453191b9dd7071854065e602239a54698809e3876", "HK 1.05"},
        {"16e3cd813d6cb884192423d20a8131935aacfdf85a6c7ba63f39d5778c81379f",
         "259af1964cf9ac756d4e607a50e4883b6d8410ce79df6c70d875c3f759814c07", "English update V1"},
        {"7ed7718e36eb0a0030be91eae576e03f24f61c684a30b65409efc07555ffb772",
         "2b49e563377817b99517e017e47aa76f2ca4e657477c36a50a5dea1c1a324c35", "English update V2"},
        {"4d6a11bc0b8a812350a6fb9d946ce864b14372c42e0a0bcc77fd981b571a8fce",
         "7f19a054a89e422276504d218101747e033511eda92fb0bec5e8b9e7416c8877", "Base 1.01"},
    };

    static String dlcLabel(byte[] header) throws IOException {
        ByteBuffer h = ByteBuffer.wrap(header);
        String id = new String(header, 64, 36, StandardCharsets.US_ASCII);
        if (h.getInt() != 0x7f434e54 || h.getInt(0x74) != 0x1b ||
                !id.matches("[A-Z]{2}[0-9]{4}-CUSA36381_[0-9]{2}-[A-Z0-9]{16}"))
            throw new IOException("Choose a CUSA36381 DLC PKG.");
        return id.substring(20);
    }

    static String check(Reader reader, long size, String slot, boolean dlc,
                        BiConsumer<String,Integer> progress) throws IOException {
        byte[] header = new byte[4096];
        byte[] chunk = new byte[1024 * 1024];
        int pos = 0;
        while (pos < header.length) {
            int n = reader.read(chunk, header.length - pos, pos);
            if (n <= 0) throw new IOException(slot + " header is incomplete.");
            System.arraycopy(chunk, 0, header, pos, n);
            pos += n;
        }
        ByteBuffer h = ByteBuffer.wrap(header);
        if (h.getInt() != 0x7f434e54 || h.getLong(0x430) != size)
            throw new IOException(slot + " is incomplete or unreadable. Select a local PKG.");
        String id = new String(header, 64, 36, StandardCharsets.US_ASCII);
        if (dlc) dlcLabel(header);
        byte[] stamp = Arrays.copyOfRange(header, 4064, 4096);
        if (!Arrays.equals(sha().digest(Arrays.copyOf(header, 4064)), stamp))
            throw new IOException(slot + " header checksum failed.");
        String expected = null;
        String name = slot;
        String key = hex(stamp);
        for (String[] ref : known) {
            if (ref[0].equals(key)) {
                expected = ref[1];
                name = ref[2];
                break;
            }
        }
        long start = h.getLong(0x410), length = h.getLong(0x418);
        if (start < 4096 || length <= 0 || start > size - length)
            throw new IOException(slot + " has an invalid data range.");
        byte[] image = Arrays.copyOfRange(header, 0x440, 0x460);
        boolean checkImage = expected == null && !Arrays.equals(image, new byte[32]);
        MessageDigest hash = sha();
        int last = -1;
        for (long offset = 0; offset < size;) {
            int percent = (int)(100 * offset / size);
            if (last != percent) progress.accept("Checking " + name, last = percent);
            int n = reader.read(chunk, (int)Math.min(chunk.length, size - offset), offset);
            if (n <= 0) throw new IOException(name + " read failed at byte " + offset);
            if (checkImage) {
                long from = Math.max(start, offset), to = Math.min(start + length, offset + n);
                if (from < to) hash.update(chunk, (int)(from - offset), (int)(to - from));
            } else if (expected != null) hash.update(chunk, 0, n);
            offset += n;
        }
        if ((expected != null && !expected.equals(hex(hash.digest()))) ||
                (checkImage && !Arrays.equals(image, hash.digest())))
            throw new IOException(name + " checksum failed. Replace this file before installing.");
        progress.accept(name + (expected != null || checkImage ? " checksum matched" : " readable"), 100);
        return id.substring(20);
    }
}
