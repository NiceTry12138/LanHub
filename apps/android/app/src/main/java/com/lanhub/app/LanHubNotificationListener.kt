package com.lanhub.app

import android.service.notification.NotificationListenerService
import android.service.notification.StatusBarNotification
import java.util.concurrent.atomic.AtomicInteger

class LanHubNotificationListener : NotificationListenerService() {
    companion object {
        @Volatile
        var isConnected: Boolean = false
            private set

        private val unreadCount = AtomicInteger(-1)

        fun currentCount(): Int = if (isConnected) unreadCount.get() else -1
    }

    override fun onListenerConnected() {
        super.onListenerConnected()
        isConnected = true
        refreshCount()
    }

    override fun onListenerDisconnected() {
        super.onListenerDisconnected()
        isConnected = false
        unreadCount.set(-1)
    }

    override fun onNotificationPosted(sbn: StatusBarNotification?) {
        refreshCount()
    }

    override fun onNotificationRemoved(sbn: StatusBarNotification?) {
        refreshCount()
    }

    private fun refreshCount() {
        try {
            val active = activeNotifications ?: emptyArray()
            val count = active.count { !it.isOngoing }
            unreadCount.set(count)
        } catch (_: Exception) {
            unreadCount.set(-1)
        }
    }
}
