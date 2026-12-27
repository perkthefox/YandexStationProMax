package com.openstation.launcher

import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager

/** The account screen stays in its own UID. No data or launch extras cross this boundary. */
internal object LiveEntry {
    const val PACKAGE = "com.perkthefox.station.live"
    const val ACTIVITY = "$PACKAGE.LiveLoginActivity"
    const val LABEL = "GPT Live"

    fun eligible(
        signatures: Int, pkg: String, activity: String, enabled: Boolean, exported: Boolean
    ): Boolean = signatures == PackageManager.SIGNATURE_MATCH && pkg == PACKAGE &&
        activity == ACTIVITY && enabled && exported

    fun resolve(context: Context): Intent? = runCatching {
        val pm = context.packageManager
        val intent = Intent().setClassName(PACKAGE, ACTIVITY)
        val info = pm.resolveActivity(intent, 0)?.activityInfo ?: return null
        val app = info.applicationInfo
        val enabled = info.enabled && app.enabled && app.flags and ApplicationInfo.FLAG_SUSPENDED == 0
        intent.takeIf {
            info.targetActivity == null && info.permission == null &&
                eligible(pm.checkSignatures(context.packageName, PACKAGE), info.packageName, info.name,
                    enabled, info.exported)
        }
    }.getOrNull()

    fun actions(phone: () -> Unit, live: (() -> Unit)?, android: (() -> Unit)?) = buildList {
        add(Item("Управление с телефона", click = phone))
        // Deliberate remote-control entry only. Do not publish it to the voice control tree.
        if (live != null) add(Item(LABEL, private = true, click = live))
        if (android != null) add(Item("Настройки Android", click = android))
    }
}
