// Copyright (C) 2026 Elbert Pol
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#ifndef QOS2SYSTEMTRAYICON_H
#define QOS2SYSTEMTRAYICON_H

#include "qos2context.h"

#include <qpa/qplatformsystemtrayicon.h>

#include <QtGui/QIcon>
#include <QtCore/QPointer>
#include <QtCore/QString>

QT_BEGIN_NAMESPACE

class QOS2TrayBalloon;

// System tray icon for OS/2, shown by the "Extended system tray" (xsystray)
// widget in the XCenter/eCenter. The widget's API DLL (XSYSTRAY.DLL) is loaded
// at run time, so applications still start when it is not installed; the tray
// is then simply reported as unavailable.
class QOS2SystemTrayIcon : public QPlatformSystemTrayIcon
{
public:
    QOS2SystemTrayIcon();
    ~QOS2SystemTrayIcon() override;

    void init() override;
    void cleanup() override;
    void updateIcon(const QIcon &icon) override;
    void updateToolTip(const QString &tooltip) override;
    void updateMenu(QPlatformMenu *) override {}
    QRect geometry() const override;
    void showMessage(const QString &title, const QString &msg,
                     const QIcon &icon, MessageIcon iconType, int msecs) override;

    bool isSystemTrayAvailable() const override;
    bool supportsMessages() const override;

    // Called from the window procedure of the notification window.
    MRESULT handleMessage(ULONG msg, MPARAM mp1, MPARAM mp2);

private:
    bool ensureWindow();
    void addToTray();
    void removeFromTray();

    HWND mHwnd = NULLHANDLE;
    HPOINTER mHIcon = NULLHANDLE;
    QIcon mIcon;
    QString mToolTip;
    bool mInTray = false;
    QPointer<QOS2TrayBalloon> mBalloon;
};

QT_END_NAMESPACE

#endif // QOS2SYSTEMTRAYICON_H
