// SPDX-License-Identifier: GPL-2.0-or-later
package com.vwport.unicornoverlord;
import java.io.*;
import java.nio.ByteBuffer;

public class PackageCheckTest {
    static String check(File f, boolean dlc, boolean damage) throws Exception {
        try (var channel = new FileInputStream(f).getChannel()) {
            return PackageCheck.check((buf,len,pos) -> {
                int n = channel.read(ByteBuffer.wrap(buf,0,Math.min(len,524287)),pos);
                if (damage && pos+n == f.length()) buf[n-1] ^= 1;
                return n;
            }, channel.size(), "PKG", dlc, (msg,p) -> { if (p == 100) System.out.println(msg); });
        }
    }
    public static void main(String[] args) throws Exception {
        for (String arg : args) {
            File f = new File(arg);
            boolean dlc = f.getName().contains("PRIVILEGEDEMBLEM");
            String label = check(f,dlc,false);
            if (!label.equals(dlc ? "PRIVILEGEDEMBLEM" : "UNICORNOVERLORD0")) throw new AssertionError(label);
            if (dlc || arg.contains("patch-v2")) {
                try { check(f,dlc,true); throw new AssertionError("accepted damaged file"); }
                catch (IOException e) {
                    if (!e.getMessage().contains("checksum failed")) throw e;
                    System.out.println(e.getMessage());
                }
            }
        }
    }
}
