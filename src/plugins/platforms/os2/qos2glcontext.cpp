// OpenGL for the OS/2 platform plugin through OSMesa8.dll (Mesa for OS/2).
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "qos2glcontext.h"

#ifndef QT_NO_OPENGL

#include "qos2window.h"

#include <QtGui/QOffscreenSurface>
#include <QtGui/QOpenGLContext>
#include <QtGui/qopengl.h>

#include <type_traits>

QT_BEGIN_NAMESPACE

/*
    OSMesa8.dll draws with the GPU if one of its backends knows it, otherwise with the CPU. The DLL
    is loaded when OpenGL is needed for the first time; without it Qt works as before, and
    QOpenGLContext::create() returns false.

    A finished picture goes to the window in one of two ways: the GPU copies it there itself
    (os2_mesa_present, OSMesa8.dll 0.10.17 or later), or it goes through memory and GpiDrawBits.

    Environment:
      QT_OS2_OPENGL=0            no OpenGL
      QT_OS2_OPENGL_DIRECT=0     always through memory
      QT_OS2_OPENGL_FPS=n        pictures per second of an animated window (see QOS2Window), 0 no limit
      QT_OS2_THREADED_OPENGL=1   tell Qt that other threads than the first one may draw
      QT_OS2_QUICK_OPENGL=1      Qt Quick draws with OpenGL, not with its software renderer
    Log: QT_LOGGING_RULES=qt.qpa.gl.info=true
*/

Q_LOGGING_CATEGORY(lcQpaGl, "qt.qpa.gl", QtWarningMsg)

namespace {

// From GL/osmesa.h
enum {
    OsMesaBgra = 0x1,
    OsMesaFormat = 0x22,
    OsMesaDepthBits = 0x30,
    OsMesaStencilBits = 0x31,
    OsMesaProfile = 0x33,
    OsMesaCoreProfile = 0x34,
    OsMesaCompatProfile = 0x35,
    OsMesaContextMajorVersion = 0x36,
    OsMesaContextMinorVersion = 0x37
};

struct Mesa
{
    osmesa_context *(*createContextAttribs)(const int *attribs, osmesa_context *share) = nullptr;
    void (*destroyContext)(osmesa_context *context) = nullptr;
    unsigned char (*makeCurrent)(osmesa_context *context, void *buffer, unsigned type,
                                 int width, int height) = nullptr;
    QFunctionPointer (*getProcAddress)(const char *name) = nullptr;
    int (*present)(const int *rects, int count) = nullptr;

    void (*finish)() = nullptr;
    const GLubyte *(*getString)(GLenum name) = nullptr;
    void (*getIntegerv)(GLenum name, GLint *value) = nullptr;

    bool ok = false;

    Mesa();
};

Mesa::Mesa()
{
    if (qgetenv("QT_OS2_OPENGL") == "0") {
        qCInfo(lcQpaGl) << "Switched off with QT_OS2_OPENGL=0";
        return;
    }

    HMODULE hmod = NULLHANDLE;
    char failed[CCHMAXPATH] = "";
    APIRET arc = DosLoadModule(failed, sizeof(failed), "OSMESA8", &hmod);
    if (arc != NO_ERROR) {
        qCInfo(lcQpaGl) << "OSMesa8.dll cannot be loaded:" << DV(arc) << DV(failed);
        return;
    }

    const auto resolve = [hmod](const char *name, auto &func) {
        PFN pfn = nullptr;
        if (DosQueryProcAddr(hmod, 0, name, &pfn) == NO_ERROR)
            func = reinterpret_cast<std::decay_t<decltype(func)>>(reinterpret_cast<void *>(pfn));
    };
    resolve("_OSMesaCreateContextAttribs", createContextAttribs);
    resolve("_OSMesaDestroyContext", destroyContext);
    resolve("_OSMesaMakeCurrent", makeCurrent);
    resolve("_OSMesaGetProcAddress", getProcAddress);
    if (qgetenv("QT_OS2_OPENGL_DIRECT") != "0")
        resolve("_os2_mesa_present", present);

    if (createContextAttribs && destroyContext && makeCurrent && getProcAddress) {
        finish = reinterpret_cast<decltype(finish)>(getProcAddress("glFinish"));
        getString = reinterpret_cast<decltype(getString)>(getProcAddress("glGetString"));
        getIntegerv = reinterpret_cast<decltype(getIntegerv)>(getProcAddress("glGetIntegerv"));
        ok = finish && getString && getIntegerv;
    }

    if (!ok)
        qWarning("OSMesa8.dll does not have the functions that Qt needs, there is no OpenGL");
}

const Mesa &mesa()
{
    static const Mesa instance;
    return instance;
}

// PM and Gpi switch exceptions of the FPU on. OpenGL counts with values that are not finite.
inline void maskFpuExceptions()
{
    unsigned short cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    if ((cw & 0x3f) != 0x3f) {
        cw |= 0x3f;
        __asm__ __volatile__("fnclex; fldcw %0" : : "m"(cw));
    }
}

inline ULONG milliseconds()
{
    ULONG ms = 0;
    DosQuerySysInfo(QSV_MS_COUNT, QSV_MS_COUNT, &ms, sizeof(ms));
    return ms ? ms : 1;
}

QSize clientSize(HWND hwnd)
{
    RECTL rcl;
    if (hwnd == NULLHANDLE || !WinQueryWindowRect(hwnd, &rcl))
        return QSize(1, 1);
    // A minimized or not yet sized window: Mesa needs at least one pixel.
    return QSize(qMax<LONG>(rcl.xRight - rcl.xLeft, 1), qMax<LONG>(rcl.yTop - rcl.yBottom, 1));
}

const int MaxParts = 64;

// The visible parts of the window for os2_mesa_present, six numbers each: x and y in the picture,
// x and y on the screen, width, height, all from the top left corner. Returns -1 if they are not
// known or if the window has another size than the picture.
int visibleParts(HWND hwnd, const QSize &size, int *part)
{
    if (clientSize(hwnd) != size)
        return -1;

    POINTL at = { 0, 0 };
    if (!WinMapWindowPoints(hwnd, HWND_DESKTOP, &at, 1)) // the bottom left corner
        return -1;

    HPS hps = WinGetPS(hwnd);
    if (hps == NULLHANDLE)
        return -1;

    int count = -1;
    HRGN hrgn = GpiCreateRegion(hps, 0, nullptr);
    if (hrgn != NULLHANDLE && hrgn != RGN_ERROR) {
        RECTL rcls[MaxParts];
        RGNRECT ctl;
        memset(&ctl, 0, sizeof(ctl));
        ctl.ircStart = 1;
        ctl.crc = MaxParts;
        ctl.ulDirection = RECTDIR_LFRT_TOPBOT;

        const LONG kind = WinQueryVisibleRegion(hwnd, hrgn);
        if (kind == RGN_NULL) {
            count = 0;
        } else if ((kind == RGN_RECT || kind == RGN_COMPLEX)
                   && GpiQueryRegionRects(hps, hrgn, nullptr, &ctl, rcls)
                   && ctl.crcReturned < ULONG(MaxParts)) {
            const LONG screenWidth = WinQuerySysValue(HWND_DESKTOP, SV_CXSCREEN);
            const LONG screenHeight = WinQuerySysValue(HWND_DESKTOP, SV_CYSCREEN);
            count = 0;
            for (ULONG i = 0; i < ctl.crcReturned; ++i) {
                // Neither outside of the picture nor outside of the screen.
                const LONG x0 = qMax<LONG>(qMax<LONG>(rcls[i].xLeft, 0), -at.x);
                const LONG y0 = qMax<LONG>(qMax<LONG>(rcls[i].yBottom, 0), -at.y);
                const LONG x1 = qMin<LONG>(qMin<LONG>(rcls[i].xRight, size.width()), screenWidth - at.x);
                const LONG y1 = qMin<LONG>(qMin<LONG>(rcls[i].yTop, size.height()), screenHeight - at.y);
                if (x1 <= x0 || y1 <= y0)
                    continue;
                *part++ = x0;
                *part++ = size.height() - y1;
                *part++ = at.x + x0;
                *part++ = screenHeight - (at.y + y1);
                *part++ = x1 - x0;
                *part++ = y1 - y0;
                ++count;
            }
        }
        GpiDestroyRegion(hps, hrgn);
    }

    WinReleasePS(hps);
    return count;
}

thread_local QOS2GLContext *tCurrent = nullptr;

} // unnamed namespace

bool QOS2GLContext::isSupported()
{
    return mesa().ok;
}

QOS2GLContext::QOS2GLContext(QOpenGLContext *context)
{
    if (!isSupported())
        return;

    const QSurfaceFormat wanted = context->format();
    const int depth = wanted.depthBufferSize() < 0 ? 24 : wanted.depthBufferSize();
    const int stencil = wanted.stencilBufferSize() < 0 ? 8 : wanted.stencilBufferSize();

    osmesa_context *share = nullptr;
    if (auto *other = static_cast<QOS2GLContext *>(context->shareHandle()))
        share = other->mContext;

    const auto create = [&](int profile, int major, int minor) {
        const int attribs[] = { OsMesaFormat, OsMesaBgra,
                                OsMesaDepthBits, depth,
                                OsMesaStencilBits, stencil,
                                OsMesaProfile, profile,
                                OsMesaContextMajorVersion, major,
                                OsMesaContextMinorVersion, minor,
                                0, 0 };
        mContext = mesa().createContextAttribs(attribs, share);
        return mContext != nullptr;
    };

    maskFpuExceptions();

    // Mesa gives the version that was asked for or a higher one. If it does not have it, take the
    // next lower one, as Qt does it on other systems.
    const int version = wanted.majorVersion() * 10 + wanted.minorVersion();
    if (wanted.profile() == QSurfaceFormat::CoreProfile && version >= 32) {
        static const int versions[] = { 46, 45, 44, 43, 42, 41, 40, 33, 32 };
        for (int v : versions) {
            if (v <= version && create(OsMesaCoreProfile, v / 10, v % 10))
                break;
        }
    } else {
        // Without a profile a program can live with either, some backends have the higher versions
        // only with the core profile.
        if (!create(OsMesaCompatProfile, qMax(wanted.majorVersion(), 1), wanted.minorVersion())
            && (wanted.profile() != QSurfaceFormat::NoProfile || version < 32
                || !create(OsMesaCoreProfile, wanted.majorVersion(), wanted.minorVersion()))) {
            create(OsMesaCompatProfile, 1, 0);
        }
    }

    if (!mContext) {
        qCWarning(lcQpaGl) << "Mesa cannot make a context for" << wanted << DV(share);
        return;
    }
    mSharing = share != nullptr;

    // Ask the context what it is, and leave the one of the program current.
    QOS2GLContext *previous = tCurrent;
    mFormat = wanted;
    mFormat.setDepthBufferSize(depth);
    mFormat.setStencilBufferSize(stencil);
    if (bind(NULLHANDLE, QSize(1, 1))) {
        readFormat();
        if (previous)
            previous->rebind();
        else
            doneCurrent();
    } else {
        qCWarning(lcQpaGl) << "The new context cannot be made current";
        mesa().destroyContext(mContext);
        mContext = nullptr;
    }
}

QOS2GLContext::~QOS2GLContext()
{
    if (!mContext)
        return;
    doneCurrent();
    maskFpuExceptions();
    mesa().destroyContext(mContext);
}

void QOS2GLContext::readFormat()
{
    mFormat.setRenderableType(QSurfaceFormat::OpenGL);
    mFormat.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    mFormat.setSwapInterval(0);
    mFormat.setSamples(0);
    mFormat.setStereo(false);
    mFormat.setRedBufferSize(8);
    mFormat.setGreenBufferSize(8);
    mFormat.setBlueBufferSize(8);
    mFormat.setAlphaBufferSize(8);
    mFormat.setOption(QSurfaceFormat::DebugContext, false);

    int major = 0, minor = 0;
    const char *version = reinterpret_cast<const char *>(mesa().getString(GL_VERSION));
    if (version && QPlatformOpenGLContext::parseOpenGLVersion(version, major, minor))
        mFormat.setVersion(major, minor);

    const GLenum contextProfileMask = 0x9126, contextFlags = 0x821e;
    if (major * 10 + minor >= 32) {
        GLint value = 0;
        mesa().getIntegerv(contextProfileMask, &value);
        mFormat.setProfile(value & 1 ? QSurfaceFormat::CoreProfile
                                     : QSurfaceFormat::CompatibilityProfile);
    } else {
        mFormat.setProfile(QSurfaceFormat::NoProfile);
    }
    GLint flags = 0;
    if (major >= 3)
        mesa().getIntegerv(contextFlags, &flags);
    mFormat.setOption(QSurfaceFormat::DeprecatedFunctions, !(flags & 1));

    qCInfo(lcQpaGl) << "New context:" << version << "on"
                    << reinterpret_cast<const char *>(mesa().getString(GL_RENDERER)) << mFormat;
}

// Lets the context draw to a picture of the given size for the window.
bool QOS2GLContext::bind(HWND hwnd, const QSize &size)
{
    maskFpuExceptions();

    if (!mImage.isNull() && hwnd == mHwnd && size == mImage.size())
        return rebind();

    // The next picture is for another window, but the program has not swapped this one yet.
    if (!mImage.isNull() && hwnd != mHwnd && mHwnd != NULLHANDLE && !mShown && rebind()) {
        mesa().finish();
        if (mesa().present)
            mesa().present(nullptr, 0); // fetch it into the memory
        mWaiting.insert(mHwnd, mImage);
    }

    QImage image(size, QImage::Format_RGB32);
    if (image.isNull()) {
        qCWarning(lcQpaGl) << "No memory for a picture of" << size;
        return false;
    }
    if (!mesa().makeCurrent(mContext, image.bits(), GL_UNSIGNED_BYTE, size.width(), size.height())) {
        // Mesa may have forgotten the old memory now, start again with the next call.
        qCWarning(lcQpaGl) << "Mesa cannot draw to a picture of" << size;
        doneCurrent();
        mImage = QImage();
        mHwnd = NULLHANDLE;
        mShown = true;
        return false;
    }

    mImage = std::move(image); // now Mesa no longer needs the memory of the old one
    mHwnd = hwnd;
    mShown = true;
    mWaiting.remove(hwnd);
    tCurrent = this;
    return true;
}

// The same picture again. Its contents stay.
bool QOS2GLContext::rebind()
{
    maskFpuExceptions();
    // constBits: the memory must not move, also when somebody else holds the picture.
    if (mImage.isNull()
        || !mesa().makeCurrent(mContext, const_cast<uchar *>(mImage.constBits()), GL_UNSIGNED_BYTE,
                               mImage.width(), mImage.height())) {
        return false;
    }
    tCurrent = this;
    return true;
}

bool QOS2GLContext::makeCurrent(QPlatformSurface *surface)
{
    if (!mContext)
        return false;

    if (surface->surface()->surfaceClass() == QSurface::Window) {
        const HWND hwnd = static_cast<QOS2Window *>(surface)->hwnd();
        if (!bind(hwnd, clientSize(hwnd)))
            return false;
        mShown = false;
        return true;
    }

    // Offscreen: the program draws into framebuffer objects. Keep the window that the context has,
    // so that its picture is still there when the program comes back to it.
    return mImage.isNull() ? bind(NULLHANDLE, QSize(1, 1)) : rebind();
}

void QOS2GLContext::doneCurrent()
{
    if (tCurrent != this)
        return;
    maskFpuExceptions();
    mesa().makeCurrent(nullptr, nullptr, 0, 0, 0);
    tCurrent = nullptr;
}

QFunctionPointer QOS2GLContext::getProcAddress(const char *procName)
{
    return mesa().ok ? mesa().getProcAddress(procName) : nullptr;
}

// The GPU puts the picture into the window itself. 1: done, 0: it cannot, -1: not for this window
// now. After 0 and -1 the picture is in mImage.
int QOS2GLContext::presentDirect(HWND hwnd)
{
    int parts[6 * MaxParts];
    int result = -1;

    if (WinLockVisRegions(HWND_DESKTOP, TRUE)) { // no window moves in between
        const int count = visibleParts(hwnd, mImage.size(), parts);
        maskFpuExceptions();
        if (count >= 0)
            result = mesa().present(parts, count) == 1;
        WinLockVisRegions(HWND_DESKTOP, FALSE);
    }
    if (result < 0) {
        maskFpuExceptions();
        mesa().present(nullptr, 0);
    }
    return result;
}

void QOS2GLContext::drawImage(HWND hwnd, const QImage &image)
{
    HPS hps = WinGetPS(hwnd);
    if (hps == NULLHANDLE)
        return;

    BITMAPINFOHEADER2 bmh;
    memset(&bmh, 0, sizeof(bmh));
    bmh.cbFix = sizeof(bmh);
    bmh.cPlanes = 1;
    bmh.cBitCount = 32;
    bmh.cx = image.width();
    bmh.cy = image.height();

    // If the window has got another size meanwhile, the top left corner stays where it is.
    const LONG y = clientSize(hwnd).height() - image.height();

    // Note: target is inclusive-inclusive, source is inclusive-exclusive
    POINTL ptls[] = { { 0, y },
                      { image.width() - 1, y + image.height() - 1 },
                      { 0, 0 },
                      { image.width(), image.height() } };

    GpiDrawBits(hps, const_cast<uchar *>(image.constBits()), reinterpret_cast<PBITMAPINFO2>(&bmh),
                4, ptls, ROP_SRCCOPY, BBO_IGNORE);

    WinReleasePS(hps);
}

void QOS2GLContext::swapBuffers(QPlatformSurface *surface)
{
    if (!mContext || surface->surface()->surfaceClass() != QSurface::Window)
        return;

    const HWND hwnd = static_cast<QOS2Window *>(surface)->hwnd();

    if (hwnd != mHwnd) {
        // The context has drawn for another window since.
        const QImage image = mWaiting.take(hwnd);
        if (!image.isNull())
            drawImage(hwnd, image);
        maskFpuExceptions();
        return;
    }

    if (mImage.isNull() || (tCurrent != this && !rebind()))
        return;

    maskFpuExceptions();
    mesa().finish(); // the picture gets into mImage here, unless the GPU has shown the last one

    // If the GPU refused, do not ask again for every picture: it stays in memory then.
    int way = 2;
    if (mesa().present && !(mRefused && milliseconds() - mRefused < 250)) {
        const int result = presentDirect(hwnd);
        if (result == 1)
            way = 1;
        mRefused = result == 0 ? milliseconds() : 0;
    }
    if (way == 2)
        drawImage(hwnd, mImage);

    if (way != mWay) {
        qCInfo(lcQpaGl) << (way == 1 ? "The GPU shows the picture" : "The picture goes through memory")
                        << mImage.size();
        mWay = way;
    }
    mShown = true;
    maskFpuExceptions();
}

QOS2OffscreenSurface::QOS2OffscreenSurface(QOffscreenSurface *surface)
    : QPlatformOffscreenSurface(surface)
    , mFormat(surface->requestedFormat())
{
}

QT_END_NAMESPACE

#endif // QT_NO_OPENGL
