// Copyright (C) 2026 Elbert Pol
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "qos2systemtrayicon.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <stdio.h>
#include <QtCore/QStringList>

#ifndef BEGIN_LIBPATH
#define BEGIN_LIBPATH 1
#endif
#ifndef END_LIBPATH
#define END_LIBPATH 2
#endif
#ifndef LIBPATHSTRICT
#define LIBPATHSTRICT 3
#endif
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>
#include <QtGui/QFont>
#include <QtGui/QFontMetrics>
#include <QtGui/QImage>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPalette>
#include <QtGui/QRasterWindow>
#include <QtGui/QScreen>
#include <qpa/qplatformscreen.h>

QT_BEGIN_NAMESPACE

Q_LOGGING_CATEGORY(lcQpaOS2TrayIcon, "qt.qpa.trayicon", QtWarningMsg)

// ---------------------------------------------------------------------------
// The xsystray API (Extended system tray widget for XCenter/eCenter by
// Dmitriy Kuminov). Only the interface is declared here; the functions live in
// XSYSTRAY.DLL, which comes with the widget and is loaded at run time.
// ---------------------------------------------------------------------------

namespace {

// notification codes in SHORT2FROMMP(mp1) of the notification message
enum { XST_IN_MOUSE = 0x0001, XST_IN_CONTEXT = 0x0002, XST_IN_WHEEL = 0x0003 };

struct XSTMOUSEMSG
{
    ULONG  ulMouseMsg;     // WM_BUTTONxyyy
    POINTS ptsPointerPos;  // global pointer position
    USHORT fsHitTestRes;
    USHORT fsFlags;
};

struct XSTCONTEXTMSG
{
    POINTS ptsPointerPos;  // global pointer position
    USHORT fPointer;
};

typedef BOOL (* EXPENTRY PFN_xstQuerySysTrayVersion)(PULONG, PULONG, PULONG);
typedef BOOL (* EXPENTRY PFN_xstAddSysTrayIcon)(HWND, USHORT, HPOINTER, PCSZ, ULONG, ULONG);
typedef BOOL (* EXPENTRY PFN_xstReplaceSysTrayIcon)(HWND, USHORT, HPOINTER);
typedef BOOL (* EXPENTRY PFN_xstRemoveSysTrayIcon)(HWND, USHORT);
typedef BOOL (* EXPENTRY PFN_xstSetSysTrayIconToolTip)(HWND, USHORT, PCSZ);
typedef BOOL (* EXPENTRY PFN_xstQuerySysTrayIconRect)(HWND, USHORT, PRECTL);
typedef ULONG (* EXPENTRY PFN_xstGetSysTrayCreatedMsgId)();
typedef ULONG (* EXPENTRY PFN_xstGetSysTrayMaxTextLen)();

struct XsysTrayApi
{
    PFN_xstQuerySysTrayVersion queryVersion = nullptr;
    PFN_xstAddSysTrayIcon addIcon = nullptr;
    PFN_xstReplaceSysTrayIcon replaceIcon = nullptr;
    PFN_xstRemoveSysTrayIcon removeIcon = nullptr;
    PFN_xstSetSysTrayIconToolTip setToolTip = nullptr;
    PFN_xstQuerySysTrayIconRect queryIconRect = nullptr;
    PFN_xstGetSysTrayCreatedMsgId createdMsgId = nullptr;
    PFN_xstGetSysTrayMaxTextLen maxTextLen = nullptr;

    ULONG wmCreated = 0;     // sent again when the tray widget is (re)created
    ULONG textLen = 0;       // maximum tooltip length
    bool ok = false;
};

// All folders OS/2 searches for DLLs: BEGINLIBPATH, LIBPATH (CONFIG.SYS),
// ENDLIBPATH, in that order.
static QStringList os2LibPathDirs()
{
    QStringList dirs;
    auto addList = [&dirs](const QString &list) {
        const QStringList parts = list.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        for (QString d : parts) {
            d = d.trimmed();
            if (!d.isEmpty() && d != QLatin1String("."))
                dirs << d;
        }
    };
    static CHAR buf[1024];
    buf[0] = 0;
    if (DosQueryExtLIBPATH(buf, BEGIN_LIBPATH) == NO_ERROR)
        addList(QString::fromLocal8Bit(buf));

    ULONG boot = 0;
    DosQuerySysInfo(QSV_BOOT_DRIVE, QSV_BOOT_DRIVE, &boot, sizeof(boot));
    const QString cfg = QString(QChar(char16_t(u'A' + boot - 1))) + QStringLiteral(":\\CONFIG.SYS");
    if (FILE *f = fopen(QFile::encodeName(cfg).constData(), "r")) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            QString l = QString::fromLocal8Bit(line).trimmed();
            if (l.startsWith(QLatin1String("LIBPATH="), Qt::CaseInsensitive))
                addList(l.mid(8));
        }
        fclose(f);
    }

    buf[0] = 0;
    if (DosQueryExtLIBPATH(buf, END_LIBPATH) == NO_ERROR)
        addList(QString::fromLocal8Bit(buf));
    return dirs;
}

static PFN xstProc(HMODULE hmod, const char *name)
{
    PFN pfn = nullptr;
    if (DosQueryProcAddr(hmod, 0, (PSZ)name, &pfn) != NO_ERROR)
        return nullptr;
    return pfn;
}

const XsysTrayApi &xst()
{
    static XsysTrayApi api;
    static bool tried = false;
    if (tried)
        return api;
    tried = true;

    // There are two files called XSYSTRAY.DLL with the same internal module
    // name: the XCenter widget (<XWP>\plugins\xcenter, already loaded by
    // PMSHELL, no xst* exports) and the small API DLL that must be in the
    // LIBPATH. Loading by module name may hand us the widget, so we search
    // the LIBPATH folders ourselves and load each candidate by full path,
    // with LIBPATHSTRICT on, and only accept one that exports the API.
    QStringList candidates;
    const QString envPath = qEnvironmentVariable("XSYSTRAY_DLL");
    if (!envPath.isEmpty())
        candidates << envPath;
    for (const QString &d : os2LibPathDirs()) {
        QString f = d;
        if (!f.endsWith(QLatin1Char('\\')) && !f.endsWith(QLatin1Char('/')))
            f += QLatin1Char('\\');
        f += QStringLiteral("xsystray.dll");
        if (QFileInfo::exists(f) && !candidates.contains(f, Qt::CaseInsensitive))
            candidates << f;
    }

    CHAR oldStrict[8] = "";
    DosQueryExtLIBPATH(oldStrict, LIBPATHSTRICT);
    const bool wasStrict = (oldStrict[0] == 'T' || oldStrict[0] == 't');
    if (!wasStrict)
        DosSetExtLIBPATH((PSZ)"T", LIBPATHSTRICT);

    HMODULE hmod = NULLHANDLE;
    for (const QString &c : std::as_const(candidates)) {
        CHAR err[CCHMAXPATH] = "";
        HMODULE h = NULLHANDLE;
        const QByteArray path = QDir::toNativeSeparators(c).toLocal8Bit();
        const APIRET rc = DosLoadModule(err, sizeof(err), (PSZ)path.constData(), &h);
        if (rc != NO_ERROR) {
            qCDebug(lcQpaOS2TrayIcon) << "cannot load" << c << "rc" << rc << err;
            continue;
        }
        CHAR got[CCHMAXPATH] = "";
        DosQueryModuleName(h, sizeof(got), got);
        if (!xstProc(h, "xstQuerySysTrayVersion")) {
            qCInfo(lcQpaOS2TrayIcon) << c << "-> got" << got
                                     << "which has no xst* exports (XCenter widget?)";
            DosFreeModule(h);
            continue;
        }
        qCDebug(lcQpaOS2TrayIcon) << "using xsystray API from" << got;
        hmod = h;
        break;
    }
    if (!wasStrict)
        DosSetExtLIBPATH((PSZ)"F", LIBPATHSTRICT);

    if (!hmod) {
        qCInfo(lcQpaOS2TrayIcon) << "xsystray API DLL not available (tried" << candidates
                                 << "); put the API XSYSTRAY.DLL (about 3.6 KB) in the LIBPATH"
                                    " or set XSYSTRAY_DLL to its full path";
        return api;
    }

#define R(var, name) \
    api.var = reinterpret_cast<decltype(api.var)>(xstProc(hmod, name)); \
    if (!api.var) { qCWarning(lcQpaOS2TrayIcon) << "XSYSTRAY.DLL lacks" << name; return api; }

    R(queryVersion, "xstQuerySysTrayVersion");
    R(addIcon, "xstAddSysTrayIcon");
    R(replaceIcon, "xstReplaceSysTrayIcon");
    R(removeIcon, "xstRemoveSysTrayIcon");
    R(setToolTip, "xstSetSysTrayIconToolTip");
    R(queryIconRect, "xstQuerySysTrayIconRect");
    R(createdMsgId, "xstGetSysTrayCreatedMsgId");
    R(maxTextLen, "xstGetSysTrayMaxTextLen");
#undef R

    api.wmCreated = api.createdMsgId();
    api.textLen = api.maxTextLen();
    api.ok = true;
    // The DLL stays loaded for the lifetime of the process (no DosFreeModule).
    return api;
}

const ULONG WM_XST_NOTIFY = WM_USER + 1000;
const USHORT TrayIconId = 0;
const char TrayWindowClass[] = "Qt6.QTrayIcon";

MRESULT EXPENTRY QtTrayWindowProc(HWND hwnd, ULONG msg, MPARAM mp1, MPARAM mp2)
{
    auto *that = static_cast<QOS2SystemTrayIcon *>(WinQueryWindowPtr(hwnd, QWL_USER));
    if (that)
        return that->handleMessage(msg, mp1, mp2);
    return WinDefWindowProc(hwnd, msg, mp1, mp2);
}

int screenHeight()
{
    return int(WinQuerySysValue(HWND_DESKTOP, SV_CYSCREEN));
}

QPoint toQPoint(const POINTS &pts)
{
    // PM counts y from the bottom of the screen
    return QPoint(pts.x, screenHeight() - (pts.y + 1));
}

// Creates a PM icon (HPOINTER) of the system icon size from a QIcon.
HPOINTER createHPointer(const QIcon &icon)
{
    if (icon.isNull())
        return NULLHANDLE;

    const int w = int(WinQuerySysValue(HWND_DESKTOP, SV_CXICON));
    const int h = int(WinQuerySysValue(HWND_DESKTOP, SV_CYICON));

    // Use the closest size we have and centre smaller images (scaling e.g. a
    // 32 px image to 40 px looks bad); larger ones are scaled down.
    QSize size = icon.actualSize(QSize(w, h));
    if (size.isEmpty())
        return NULLHANDLE;
    QImage src = icon.pixmap(size).toImage();
    if (src.isNull())
        return NULLHANDLE;
    if (src.width() > w || src.height() > h)
        src = src.scaled(w, h, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QImage color(w, h, QImage::Format_ARGB32);
    color.fill(Qt::transparent);
    {
        QPainter p(&color);
        p.drawImage((w - src.width()) / 2, (h - src.height()) / 2, src);
    }
    // PM bitmaps are stored bottom-up
    color = color.mirrored(false, true);

    // The pointer bitmap is twice as high: the XOR mask in the lower half (all
    // zero here) and the AND mask in the upper half (1 = transparent). Opaque
    // enough pixels are drawn, the rest is see-through and black in the colour
    // bitmap.
    QImage mask(w, h * 2, QImage::Format_Mono);
    mask.setColorCount(2);
    mask.setColor(0, qRgb(0, 0, 0));
    mask.setColor(1, qRgb(255, 255, 255));
    mask.fill(0);
    for (int y = 0; y < h; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(color.scanLine(y));
        for (int x = 0; x < w; ++x) {
            if (qAlpha(line[x]) < 128) {
                line[x] = 0;
                mask.setPixel(x, h + y, 1);
            } else {
                line[x] |= 0xFF000000;
            }
        }
    }

    HPS hps = WinGetScreenPS(HWND_DESKTOP);
    if (hps == NULLHANDLE)
        return NULLHANDLE;

    // bitmap header + 2 palette entries (for the mask)
    char bmi[sizeof(BITMAPINFOHEADER2) + sizeof(RGB2) * 2];
    memset(bmi, 0, sizeof(bmi));
    auto *bmh = reinterpret_cast<PBITMAPINFOHEADER2>(bmi);
    auto *pal = reinterpret_cast<PULONG>(bmi + sizeof(BITMAPINFOHEADER2));

    bmh->cbFix = sizeof(BITMAPINFOHEADER2);
    bmh->cx = w;
    bmh->cy = h;
    bmh->cPlanes = 1;
    bmh->cBitCount = 32;
    HBITMAP hbmColor = GpiCreateBitmap(hps, bmh, CBM_INIT,
                                       reinterpret_cast<PBYTE>(color.bits()),
                                       reinterpret_cast<PBITMAPINFO2>(bmi));

    bmh->cbFix = sizeof(BITMAPINFOHEADER2);
    bmh->cx = w;
    bmh->cy = h * 2;
    bmh->cPlanes = 1;
    bmh->cBitCount = 1;
    bmh->cclrUsed = 2;
    pal[0] = 0x00000000;
    pal[1] = 0x00FFFFFF;
    HBITMAP hbmMask = GpiCreateBitmap(hps, bmh, CBM_INIT,
                                      reinterpret_cast<PBYTE>(mask.bits()),
                                      reinterpret_cast<PBITMAPINFO2>(bmi));
    WinReleasePS(hps);

    HPOINTER hptr = NULLHANDLE;
    if (hbmColor != NULLHANDLE && hbmMask != NULLHANDLE) {
        POINTERINFO info;
        memset(&info, 0, sizeof(info));
        info.fPointer = FALSE;   // an icon, not a mouse pointer
        info.hbmPointer = hbmMask;
        info.hbmColor = hbmColor;
        hptr = WinCreatePointerIndirect(HWND_DESKTOP, &info);
        if (hptr == NULLHANDLE)
            qCWarning(lcQpaOS2TrayIcon, "WinCreatePointerIndirect failed with 0x%08lX",
                      WinGetLastError(0));
    }
    if (hbmColor != NULLHANDLE)
        GpiDeleteBitmap(hbmColor);
    if (hbmMask != NULLHANDLE)
        GpiDeleteBitmap(hbmMask);
    return hptr;
}

} // namespace

// ---------------------------------------------------------------------------
// Notification balloon. The xsystray widget does not draw balloons itself, so
// we show a small window of our own near the tray icon.
// ---------------------------------------------------------------------------

class QOS2TrayBalloon : public QRasterWindow
{
public:
    QOS2TrayBalloon(QOS2SystemTrayIcon *tray, const QString &title, const QString &text)
        : mTray(tray), mTitle(title), mText(text)
    {
        setFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                 | Qt::WindowDoesNotAcceptFocus);
        mTimer.setSingleShot(true);
        QObject::connect(&mTimer, &QTimer::timeout, this, [this] { close(); deleteLater(); });
    }

    void popup(const QRect &iconRect, int msecs)
    {
        QFont titleFont = QGuiApplication::font();
        titleFont.setBold(true);
        const QFontMetrics tfm(titleFont);
        const QFontMetrics fm(QGuiApplication::font());
        const int margin = fm.height() / 2 + 2;
        const int maxText = qMax(fm.horizontalAdvance(QLatin1Char('x')) * 45, 200);

        mTitleRect = tfm.boundingRect(QRect(0, 0, maxText, 1000), Qt::TextWordWrap, mTitle);
        mTextRect = fm.boundingRect(QRect(0, 0, maxText, 1000), Qt::TextWordWrap, mText);
        const int textW = qMax(mTitleRect.width(), mTextRect.width());
        const int gap = (!mTitle.isEmpty() && !mText.isEmpty()) ? fm.height() / 3 : 0;
        mTitleRect.moveTo(margin, margin);
        mTextRect.moveTo(margin, mTitleRect.bottom() + 1 + gap);
        mTitleRect.setWidth(textW);
        mTextRect.setWidth(textW);
        const QSize size(textW + margin * 2, mTextRect.bottom() + 1 + margin);

        // Put the balloon next to the tray icon, inside the screen.
        const QScreen *screen = QGuiApplication::primaryScreen();
        const QRect avail = screen ? screen->geometry() : QRect(0, 0, 1024, 768);
        QPoint pos;
        if (iconRect.isValid()) {
            const bool above = iconRect.center().y() > avail.center().y();
            pos.setX(iconRect.center().x() - size.width() / 2);
            pos.setY(above ? iconRect.top() - size.height() - 2 : iconRect.bottom() + 3);
        } else {
            pos = avail.bottomRight() - QPoint(size.width() + 8, size.height() + 40);
        }
        pos.setX(qBound(avail.left() + 2, pos.x(), avail.right() - size.width() - 2));
        pos.setY(qBound(avail.top() + 2, pos.y(), avail.bottom() - size.height() - 2));

        setGeometry(QRect(pos, size));
        show();
        raise();
        mTimer.start(msecs > 0 ? msecs : 10000);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QPalette pal = QGuiApplication::palette();
        p.fillRect(QRect(QPoint(0, 0), size()), pal.color(QPalette::ToolTipBase));
        p.setPen(pal.color(QPalette::Shadow));
        p.drawRect(QRect(0, 0, width() - 1, height() - 1));
        p.setPen(pal.color(QPalette::ToolTipText));
        QFont titleFont = QGuiApplication::font();
        titleFont.setBold(true);
        p.setFont(titleFont);
        p.drawText(mTitleRect, Qt::TextWordWrap, mTitle);
        p.setFont(QGuiApplication::font());
        p.drawText(mTextRect, Qt::TextWordWrap, mText);
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && mTray)
            emit mTray->messageClicked();
        mTimer.stop();
        close();
        deleteLater();
    }

private:
    QOS2SystemTrayIcon *mTray;
    QString mTitle;
    QString mText;
    QRect mTitleRect;
    QRect mTextRect;
    QTimer mTimer;
};

// ---------------------------------------------------------------------------

QOS2SystemTrayIcon::QOS2SystemTrayIcon() = default;

QOS2SystemTrayIcon::~QOS2SystemTrayIcon()
{
    cleanup();
    if (mHwnd != NULLHANDLE) {
        WinSetWindowPtr(mHwnd, QWL_USER, nullptr);
        WinDestroyWindow(mHwnd);
    }
    if (mHIcon != NULLHANDLE)
        WinDestroyPointer(mHIcon);
}

bool QOS2SystemTrayIcon::ensureWindow()
{
    if (mHwnd != NULLHANDLE)
        return true;
    if (!xst().ok)
        return false;

    static bool classRegistered = false;
    if (!classRegistered) {
        classRegistered = WinRegisterClass(NULLHANDLE, TrayWindowClass, QtTrayWindowProc,
                                           0, sizeof(PVOID));
        if (!classRegistered) {
            qCWarning(lcQpaOS2TrayIcon, "WinRegisterClass failed with 0x%08lX",
                      WinGetLastError(0));
            return false;
        }
    }

    // An object window: never shown, only receives the tray notifications.
    mHwnd = WinCreateWindow(HWND_OBJECT, TrayWindowClass, nullptr, 0, 0, 0, 0, 0,
                            NULLHANDLE, HWND_BOTTOM, 0, nullptr, nullptr);
    if (mHwnd == NULLHANDLE) {
        qCWarning(lcQpaOS2TrayIcon, "WinCreateWindow failed with 0x%08lX", WinGetLastError(0));
        return false;
    }
    WinSetWindowPtr(mHwnd, QWL_USER, this);
    return true;
}

void QOS2SystemTrayIcon::init()
{
    if (!ensureWindow())
        return;
    // The icon itself is added when it is set (updateIcon), like on Windows:
    // xsystray needs an icon handle.
}

void QOS2SystemTrayIcon::cleanup()
{
    if (mBalloon)
        mBalloon->deleteLater();
    removeFromTray();
}

void QOS2SystemTrayIcon::addToTray()
{
    if (mHwnd == NULLHANDLE || mHIcon == NULLHANDLE)
        return;
    QByteArray tip = mToolTip.toLocal8Bit();
    if (xst().textLen && ULONG(tip.size()) > xst().textLen)
        tip.truncate(int(xst().textLen));
    mInTray = xst().addIcon(mHwnd, TrayIconId, mHIcon, tip.constData(), WM_XST_NOTIFY, 0);
    qCDebug(lcQpaOS2TrayIcon) << "add to tray:" << mInTray;
}

void QOS2SystemTrayIcon::removeFromTray()
{
    if (mInTray && mHwnd != NULLHANDLE)
        xst().removeIcon(mHwnd, TrayIconId);
    mInTray = false;
}

void QOS2SystemTrayIcon::updateIcon(const QIcon &icon)
{
    mIcon = icon;
    if (!ensureWindow())
        return;

    HPOINTER hptr = createHPointer(icon);
    qCDebug(lcQpaOS2TrayIcon) << "update icon: null" << icon.isNull()
                              << "sizes" << icon.availableSizes()
                              << "hpointer" << Qt::hex << hptr;

    if (hptr == NULLHANDLE) {
        if (icon.isNull()) {
            // no icon at all: take it out of the tray
            removeFromTray();
        } else {
            // conversion failed: keep showing the previous icon
            qCWarning(lcQpaOS2TrayIcon) << "could not convert the tray icon";
            return;
        }
    } else if (mInTray) {
        const bool ok = xst().replaceIcon(mHwnd, TrayIconId, hptr);
        qCDebug(lcQpaOS2TrayIcon) << "replace icon:" << ok;
    }

    HPOINTER old = mHIcon;
    mHIcon = hptr;
    if (mHIcon != NULLHANDLE && !mInTray)
        addToTray();
    if (old != NULLHANDLE)
        WinDestroyPointer(old);
}

void QOS2SystemTrayIcon::updateToolTip(const QString &tooltip)
{
    mToolTip = tooltip;
    if (!mInTray)
        return;
    QByteArray tip = mToolTip.toLocal8Bit();
    if (xst().textLen && ULONG(tip.size()) > xst().textLen)
        tip.truncate(int(xst().textLen));
    xst().setToolTip(mHwnd, TrayIconId, tip.constData());
}

QRect QOS2SystemTrayIcon::geometry() const
{
    RECTL rcl;
    if (!mInTray || !xst().queryIconRect(mHwnd, TrayIconId, &rcl))
        return QRect();
    return QOS2::ToQRect(rcl, screenHeight());
}

void QOS2SystemTrayIcon::showMessage(const QString &title, const QString &msg,
                                     const QIcon &, MessageIcon, int msecs)
{
    if (mBalloon)
        mBalloon->deleteLater();
    if (title.isEmpty() && msg.isEmpty())
        return;
    mBalloon = new QOS2TrayBalloon(this, title, msg);
    const QRect iconRect = geometry();
    qCDebug(lcQpaOS2TrayIcon) << "show message, icon at" << iconRect;
    mBalloon->popup(iconRect, msecs);
}

bool QOS2SystemTrayIcon::isSystemTrayAvailable() const
{
    if (!xst().ok)
        return false;
    ULONG major = 0, minor = 0, revision = 0;
    // FALSE when the widget is not present in any XCenter
    return xst().queryVersion(&major, &minor, &revision);
}

bool QOS2SystemTrayIcon::supportsMessages() const
{
    return true;
}

MRESULT QOS2SystemTrayIcon::handleMessage(ULONG msg, MPARAM mp1, MPARAM mp2)
{
    if (msg == WM_XST_NOTIFY) {
        switch (SHORT2FROMMP(mp1)) {
        case XST_IN_MOUSE: {
            const auto *m = static_cast<const XSTMOUSEMSG *>(PVOIDFROMMP(mp2));
            switch (m->ulMouseMsg) {
            case WM_BUTTON1CLICK:
                emit activated(Trigger);
                break;
            case WM_BUTTON1DBLCLK:
                emit activated(DoubleClick);
                break;
            case WM_BUTTON3CLICK:
                emit activated(MiddleClick);
                break;
            default:
                break;
            }
            break;
        }
        case XST_IN_CONTEXT: {
            const auto *m = static_cast<const XSTCONTEXTMSG *>(PVOIDFROMMP(mp2));
            QPoint pos = toQPoint(m->ptsPointerPos);
            const QScreen *screen = QGuiApplication::primaryScreen();
            // The menu opens at the mouse pointer. With the XCenter at the
            // bottom it opens upwards, its last item right under the pointer:
            // releasing (or clicking again with) the right button then chose
            // that item ("Quit" in many programs). Keep the pointer just
            // outside the menu.
            if (screen) {
                const int gap = 3;
                if (pos.y() > screen->geometry().center().y())
                    pos.ry() -= gap;   // menu opens upwards
                else
                    pos.ry() += gap;   // menu opens downwards
            }
            // QSystemTrayIcon shows its QMenu on contextMenuRequested.
            emit contextMenuRequested(pos, screen ? screen->handle() : nullptr);
            // The tray belongs to another process (the WPS): activate the menu
            // so that it gets the keyboard and closes when clicking elsewhere.
            const auto windows = QGuiApplication::topLevelWindows();
            for (QWindow *w : windows) {
                if (w->isVisible() && w->type() == Qt::Popup) {
                    w->requestActivate();
                    break;
                }
            }
            emit activated(Context);
            break;
        }
        default:
            break;
        }
        return 0;
    }

    if (xst().ok && msg == xst().wmCreated) {
        // The tray widget was (re)created, e.g. after a WPS restart: add the
        // icon again.
        mInTray = false;
        addToTray();
        return 0;
    }

    return WinDefWindowProc(mHwnd, msg, mp1, mp2);
}

QT_END_NAMESPACE
