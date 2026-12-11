// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
package org.q20.modemdata;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/**
 * "Look again": sent by modem-data.sh (as root) after it created /data/local/modem, so that the app
 * starts watching a folder that did not exist when it started.
 */
public class CheckReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        ((ModemDataApp) context.getApplicationContext()).check();
    }
}
