// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
package org.q20.modemdata;

/**
 * Checks on the settings file's values before Android parses them. The file is written by root into a
 * folder only root may write, so this is a second line: whatever it says becomes a trusted cellular
 * network. Plain Java (no Android classes), so the host test runs it with a desktop JDK.
 */
final class EnvCheck {
    private static final String OCTET = "(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])";

    private EnvCheck() {}

    /** The modem's data interfaces only: rmnet0 to rmnet9. */
    static boolean iface(String s) {
        return s != null && s.matches("rmnet[0-9]");
    }

    static boolean ipv4(String s) {
        return s != null && s.matches(OCTET + "(\\." + OCTET + "){3}");
    }

    /** A numeric IPv6 address: hex groups of 1-4 digits, at most one "::", no other characters. */
    static boolean ipv6(String s) {
        if (s == null || s.length() < 2 || s.length() > 39 || !s.matches("[0-9A-Fa-f:]+")) return false;
        int dbl = s.indexOf("::");
        if (dbl >= 0 && s.indexOf("::", dbl + 1) >= 0) return false;
        if (s.contains(":::")) return false;
        if (dbl < 0 && (s.startsWith(":") || s.endsWith(":"))) return false;
        String[] groups = s.split(":", -1);
        int filled = 0;
        for (String g : groups) {
            if (g.length() > 4) return false;
            if (!g.isEmpty()) filled++;
        }
        return dbl >= 0 ? filled <= 7 : groups.length == 8;
    }

    static boolean prefix(String s, int max) {
        if (s == null || !s.matches("[0-9]{1,3}")) return false;
        int v = Integer.parseInt(s);
        return v >= 1 && v <= max;
    }

    /** A comma-separated list of up to four addresses of one family; empty is allowed. */
    static boolean dnsList(String s, boolean v6) {
        if (s == null || s.isEmpty()) return true;
        String[] parts = s.split(",", -1);
        if (parts.length > 4) return false;
        for (String p : parts) {
            if (!(v6 ? ipv6(p) : ipv4(p))) return false;
        }
        return true;
    }
}
