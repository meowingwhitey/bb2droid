// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
package org.q20.modemdata;

import android.app.Application;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.net.ConnectivityManager;
import android.net.InetAddresses;
import android.net.IpPrefix;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.NetworkAgent;
import android.net.NetworkAgentConfig;
import android.net.NetworkCapabilities;
import android.net.NetworkScore;
import android.net.RouteInfo;
import android.net.Uri;
import android.os.FileObserver;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Hands the modem's data call, as the QMI test program describes it, to ConnectivityService.
 *
 * Costs nothing while unused: no timer, no polling, no foreground service. A persistent app (its
 * process lives from boot), it watches the folder /data/local/modem with inotify (FileObserver) and
 * reads the settings file qmi-data.env only when it changes. When the folder does not exist it
 * does nothing at all, until CheckReceiver is told to look again (modem-data.sh does that after it
 * creates the folder). When STATE is "up" it registers one NetworkAgent: transport cellular,
 * capabilities INTERNET, NOT_RESTRICTED, TRUSTED, NOT_VPN, NOT_ROAMING, NOT_SUSPENDED,
 * NOT_CONGESTED, NOT_VCN_MANAGED; LinkProperties with the interface, its addresses, an on-link
 * default entry per address family (raw-IP link), DNS servers and MTU; score 50 (Wi-Fi's 60 wins).
 * A notification is shown only while the network is registered. The file's values are checked first
 * (EnvCheck: IFACE rmnet0-9, numeric addresses, prefixes, DNS lists); a file that fails is ignored.
 * The log carries no address, not even in part.
 */
public class ModemDataApp extends Application {
    static final String TAG = "Q20ModemData";
    private static final String DIR = "/data/local/modem";
    private static final String NAME = "qmi-data.env";
    private static final String CHANNEL = "modem-data";
    private static final int NOTE_ID = 1;

    private HandlerThread mThread;
    private Handler mHandler;
    private FileObserver mObserver;
    private NetworkAgent mAgent;
    private String mAgentKey;
    private String mLastState = "";
    private long mUnwantedUntil;

    @Override
    public void onCreate() {
        super.onCreate();
        mThread = new HandlerThread(TAG);
        mThread.start();
        mHandler = new Handler(mThread.getLooper());
        check();
    }

    /** Starts watching the folder if it exists (idempotent), then reads the file once. */
    void check() {
        mHandler.post(() -> {
            if (mObserver == null && new File(DIR).isDirectory()) {
                mObserver = new FileObserver(new File(DIR),
                        FileObserver.CLOSE_WRITE | FileObserver.MOVED_TO | FileObserver.CREATE
                                | FileObserver.DELETE | FileObserver.MOVED_FROM) {
                    @Override
                    public void onEvent(int event, String path) {
                        if (NAME.equals(path)) mHandler.post(ModemDataApp.this::update);
                    }
                };
                mObserver.startWatching();
                Log.i(TAG, "watching " + DIR);
            }
            update();
        });
    }

    private void notifyStatus(String text) {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (text == null) {
            nm.cancel(NOTE_ID);
            return;
        }
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, "Mobile data",
                NotificationManager.IMPORTANCE_MIN));
        nm.notify(NOTE_ID, new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_download_done)
                .setContentTitle("Mobile data")
                .setContentText(text)
                .setOngoing(true)
                .build());
    }

    private static Map<String, String> readEnv() {
        Map<String, String> env = new HashMap<>();
        try (BufferedReader r = new BufferedReader(new FileReader(new File(DIR, NAME)))) {
            String line;
            while ((line = r.readLine()) != null) {
                int eq = line.indexOf('=');
                if (eq > 0) env.put(line.substring(0, eq), line.substring(eq + 1).trim());
            }
        } catch (IOException e) {
            env.clear();
        }
        return env;
    }

    private void update() {
        try {
            Map<String, String> env = readEnv();
            String state = env.getOrDefault("STATE", "none");
            if (!state.equals(mLastState)) {
                Log.i(TAG, "state " + state + " mode=" + env.getOrDefault("MODE", "-"));
                mLastState = state;
            }
            LinkProperties lp = "up".equals(state) ? linkProperties(env) : null;
            if (lp == null) {
                dropAgent();
            } else if (mAgent == null) {
                long wait = mUnwantedUntil - System.currentTimeMillis();
                if (wait > 0) {
                    mHandler.removeCallbacksAndMessages(null);
                    mHandler.postDelayed(this::update, wait);
                } else {
                    register(lp);
                    mAgentKey = lp.toString();
                    notifyStatus("connected, " + env.getOrDefault("APN", ""));
                }
            } else if (!lp.toString().equals(mAgentKey)) {
                Log.i(TAG, "link properties changed");
                mAgent.sendLinkProperties(lp);
                mAgentKey = lp.toString();
            }
        } catch (RuntimeException e) {
            Log.e(TAG, "update failed: " + e.getClass().getSimpleName()); // the message may hold an address
        }
    }

    /** The key whose value is not acceptable, or null. Checked before anything is parsed. */
    private static String refused(Map<String, String> env) {
        if (!EnvCheck.iface(env.get("IFACE"))) return "IFACE";
        String v4 = env.getOrDefault("IPV4", ""), v6 = env.getOrDefault("IPV6", "");
        if (v4.isEmpty() && v6.isEmpty()) return "IPV4";
        if (!v4.isEmpty() && (!EnvCheck.ipv4(v4) || !EnvCheck.prefix(env.getOrDefault("PREFIX4", "32"), 32))) {
            return "IPV4";
        }
        if (!v6.isEmpty() && (!EnvCheck.ipv6(v6) || !EnvCheck.prefix(env.getOrDefault("PREFIX6", "64"), 128))) {
            return "IPV6";
        }
        if (!EnvCheck.dnsList(env.getOrDefault("DNS4", ""), false)) return "DNS4";
        if (!EnvCheck.dnsList(env.getOrDefault("DNS6", ""), true)) return "DNS6";
        if (!env.getOrDefault("MTU", "0").matches("[0-9]{1,5}")) return "MTU";
        return null;
    }

    private static LinkProperties linkProperties(Map<String, String> env) {
        String bad = refused(env);
        if (bad != null) {
            Log.w(TAG, "settings file refused: " + bad);
            return null;
        }
        String iface = env.get("IFACE");
        LinkProperties lp = new LinkProperties();
        lp.setInterfaceName(iface);
        List<LinkAddress> addresses = new ArrayList<>();
        List<InetAddress> dns = new ArrayList<>();
        try {
            String v4 = env.get("IPV4");
            if (v4 != null && !v4.isEmpty()) {
                InetAddress a = InetAddresses.parseNumericAddress(v4);
                int p = Integer.parseInt(env.getOrDefault("PREFIX4", "32"));
                addresses.add(new LinkAddress(a, p));
                lp.addRoute(new RouteInfo(new IpPrefix(a, p), null, iface, RouteInfo.RTN_UNICAST));
                lp.addRoute(new RouteInfo(new IpPrefix(InetAddresses.parseNumericAddress("0.0.0.0"), 0),
                        null, iface, RouteInfo.RTN_UNICAST));
            }
            String v6 = env.get("IPV6");
            if (v6 != null && !v6.isEmpty()) {
                InetAddress a = InetAddresses.parseNumericAddress(v6);
                int p = Integer.parseInt(env.getOrDefault("PREFIX6", "64"));
                addresses.add(new LinkAddress(a, p));
                lp.addRoute(new RouteInfo(new IpPrefix(a, p), null, iface, RouteInfo.RTN_UNICAST));
                lp.addRoute(new RouteInfo(new IpPrefix(InetAddresses.parseNumericAddress("::"), 0),
                        null, iface, RouteInfo.RTN_UNICAST));
            }
            for (String key : new String[] {"DNS4", "DNS6"}) {
                for (String s : env.getOrDefault(key, "").split(",")) {
                    if (!s.isEmpty()) dns.add(InetAddresses.parseNumericAddress(s));
                }
            }
            int mtu = Integer.parseInt(env.getOrDefault("MTU", "0"));
            if (mtu >= 576 && mtu <= 2000) lp.setMtu(mtu);
        } catch (IllegalArgumentException e) {
            Log.w(TAG, "settings file not usable: " + e.getClass().getSimpleName());
            return null;
        }
        if (addresses.isEmpty()) return null;
        lp.setLinkAddresses(addresses);
        lp.setDnsServers(dns);
        return lp;
    }

    private void register(LinkProperties lp) {
        NetworkCapabilities nc = new NetworkCapabilities.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_CELLULAR)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_TRUSTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_ROAMING)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_SUSPENDED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_CONGESTED)
                .addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VCN_MANAGED)
                .setLinkUpstreamBandwidthKbps(20000)
                .setLinkDownstreamBandwidthKbps(50000)
                .build();
        NetworkScore score = new NetworkScore.Builder().setLegacyInt(50).build();
        NetworkAgentConfig config = new NetworkAgentConfig.Builder()
                .setLegacyType(ConnectivityManager.TYPE_MOBILE)
                .setLegacyTypeName("MOBILE")
                .build();
        mAgent = new NetworkAgent(this, mThread.getLooper(), TAG, nc, lp, score, config, null) {
            @Override
            public void onNetworkUnwanted() {
                Log.i(TAG, "network unwanted by ConnectivityService; offered again in 60 s if still up");
                mUnwantedUntil = System.currentTimeMillis() + 60000;
                dropAgent();
                mHandler.postDelayed(ModemDataApp.this::update, 60000);
            }

            @Override
            public void onValidationStatus(int status, Uri redirectUri) {
                Log.i(TAG, "validation " + (status == VALIDATION_STATUS_VALID ? "valid" : "not valid"));
            }
        };
        mAgent.register();
        mAgent.markConnected();
        // No address, not even in part: the family and the prefix length only.
        StringBuilder sb = new StringBuilder("registered ").append(lp.getInterfaceName());
        for (LinkAddress la : lp.getLinkAddresses()) {
            sb.append(la.getAddress() instanceof Inet4Address ? " ipv4 set /" : " ipv6 set /").append(la.getPrefixLength());
        }
        sb.append(" dns=").append(lp.getDnsServers().size()).append(" mtu=").append(lp.getMtu());
        Log.i(TAG, sb.toString());
    }

    private void dropAgent() {
        if (mAgent != null) {
            Log.i(TAG, "unregistering");
            mAgent.unregister();
            mAgent = null;
            mAgentKey = null;
        }
        notifyStatus(null);
    }
}
