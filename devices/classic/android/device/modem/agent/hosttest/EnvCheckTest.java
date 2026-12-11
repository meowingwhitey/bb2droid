// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
package org.q20.modemdata;

/** Host test of EnvCheck (run by test_envcheck.py with a desktop JDK). Prints OK or the first failure. */
public final class EnvCheckTest {
    private static int failures;

    private static void expect(boolean got, boolean want, String what) {
        if (got != want) {
            System.out.println("FAIL " + what + " gave " + got);
            failures++;
        }
    }

    public static void main(String[] args) {
        for (String s : new String[] {"rmnet0", "rmnet9"}) expect(EnvCheck.iface(s), true, "iface " + s);
        for (String s : new String[] {"", "rmnet", "rmnet10", "wlan0", "lo", "rmnet0 ", "../rmnet0", "rmnet_data0", null}) {
            expect(EnvCheck.iface(s), false, "iface " + s);
        }
        for (String s : new String[] {"10.123.45.17", "0.0.0.0", "255.255.255.255", "8.8.8.8"}) {
            expect(EnvCheck.ipv4(s), true, "ipv4 " + s);
        }
        for (String s : new String[] {"", "10.1.2", "10.1.2.3.4", "256.1.1.1", "01.2.3.4", "1.2.3.4 ", "a.b.c.d",
                "example.com", "1.2.3.-4", null}) {
            expect(EnvCheck.ipv4(s), false, "ipv4 " + s);
        }
        for (String s : new String[] {"::1", "2001:db8::1", "fe80::", "2001:db8:0:0:0:0:0:1", "::"}) {
            expect(EnvCheck.ipv6(s), true, "ipv6 " + s);
        }
        for (String s : new String[] {"", ":", "1::2::3", "2001:db8:0:0:0:0:0:0:1", "2001:db8:0:0:0:0:1", "12345::1",
                "2001:db8::g", "2001:db8:::1", ":1:2:3:4:5:6:7", "example.com", "1.2.3.4", null}) {
            expect(EnvCheck.ipv6(s), false, "ipv6 " + s);
        }
        expect(EnvCheck.prefix("30", 32), true, "prefix 30");
        expect(EnvCheck.prefix("64", 128), true, "prefix 64/128");
        for (String s : new String[] {"0", "33", "-1", "3a", "", "1000", null}) {
            expect(EnvCheck.prefix(s, 32), false, "prefix " + s);
        }
        expect(EnvCheck.dnsList("", false), true, "dns empty");
        expect(EnvCheck.dnsList("210.220.163.82,210.220.163.83", false), true, "dns two");
        expect(EnvCheck.dnsList("2001:db8::53", true), true, "dns6 one");
        for (String s : new String[] {"210.220.163.82,", ",1.1.1.1", "1.1.1.1;2.2.2.2", "dns.example", "1.1.1.1,2001:db8::1",
                "1.1.1.1,1.1.1.1,1.1.1.1,1.1.1.1,1.1.1.1"}) {
            expect(EnvCheck.dnsList(s, false), false, "dns " + s);
        }
        System.out.println(failures == 0 ? "OK" : "FAILED " + failures);
        System.exit(failures == 0 ? 0 : 1);
    }
}
