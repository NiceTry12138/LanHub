package com.lanhub.app

import android.app.Notification
import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import org.json.JSONArray
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

class LanHubNotificationListener : NotificationListenerService() {
    companion object {
        @Volatile
        var isConnected: Boolean = false
            private set

        private val unreadCount = AtomicInteger(-1)
        private val notificationsJsonRef = AtomicReference("[]")

        fun currentCount(): Int = if (isConnected) unreadCount.get() else -1
        fun currentNotificationsJson(): String = if (isConnected) notificationsJsonRef.get() else "[]"
    }

    private val timeFmt = SimpleDateFormat("HH:mm", Locale.getDefault())

    override fun onListenerConnected() {
        super.onListenerConnected()
        isConnected = true
        refreshNotifications()
    }

    override fun onListenerDisconnected() {
        super.onListenerDisconnected()
        isConnected = false
        unreadCount.set(-1)
        notificationsJsonRef.set("[]")
    }

    override fun onNotificationPosted(sbn: StatusBarNotification?) {
        refreshNotifications()
    }

    override fun onNotificationRemoved(sbn: StatusBarNotification?) {
        refreshNotifications()
    }

    private fun refreshNotifications() {
        try {
            val active = activeNotifications ?: emptyArray()
            val nonOngoing = active.filter { !it.isOngoing }
            unreadCount.set(nonOngoing.size)

            val arr = JSONArray()
            val sorted = nonOngoing.sortedByDescending { it.postTime }.take(15)
            for (sbn in sorted) {
                val extras = sbn.notification?.extras ?: continue
                val title = extras.getCharSequence(Notification.EXTRA_TITLE)?.toString()?.trim().orEmpty()
                val text = extras.getCharSequence(Notification.EXTRA_TEXT)?.toString()?.trim().orEmpty()
                if (title.isEmpty() && text.isEmpty()) continue

                val appLabel = resolveAppLabel(sbn.packageName)
                val obj = JSONObject()
                obj.put("app", appLabel)
                obj.put("title", title.take(120))
                obj.put("text", text.take(240))
                obj.put("time", timeFmt.format(Date(sbn.postTime)))
                arr.put(obj)
            }
            notificationsJsonRef.set(arr.toString())
        } catch (_: Exception) {
            unreadCount.set(-1)
            notificationsJsonRef.set("[]")
        }
    }

    private fun resolveAppLabel(pkg: String): String {
        return try {
            val ai = packageManager.getApplicationInfo(pkg, 0)
            packageManager.getApplicationLabel(ai).toString()
        } catch (_: Exception) {
            pkg.substringAfterLast('.')
        }
    }
}
