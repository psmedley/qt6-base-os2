// OpenGL for the OS/2 platform plugin through OSMesa8.dll (Mesa for OS/2).
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#ifndef QOS2GLCONTEXT_H
#define QOS2GLCONTEXT_H

#include "qos2context.h"

#include <QtGui/qtguiglobal.h>

#ifndef QT_NO_OPENGL

#include <qpa/qplatformoffscreensurface.h>
#include <qpa/qplatformopenglcontext.h>

#include <QtCore/QHash>
#include <QtGui/QImage>
#include <QtGui/QSurfaceFormat>

struct osmesa_context;

QT_BEGIN_NAMESPACE

Q_DECLARE_LOGGING_CATEGORY(lcQpaGl)

class QOS2GLContext : public QPlatformOpenGLContext
{
public:
    explicit QOS2GLContext(QOpenGLContext *context);
    ~QOS2GLContext() override;

    // Whether OSMesa8.dll is there. Loads it the first time.
    static bool isSupported();

    QSurfaceFormat format() const override { return mFormat; }

    bool makeCurrent(QPlatformSurface *surface) override;
    void doneCurrent() override;
    void swapBuffers(QPlatformSurface *surface) override;
    QFunctionPointer getProcAddress(const char *procName) override;

    bool isSharing() const override { return mSharing; }
    bool isValid() const override { return mContext != nullptr; }

private:
    bool bind(HWND hwnd, const QSize &size);
    bool rebind();
    void readFormat();
    int presentDirect(HWND hwnd);
    static void drawImage(HWND hwnd, const QImage &image);

    osmesa_context *mContext = nullptr;
    QSurfaceFormat mFormat;
    bool mSharing = false;

    // What the context draws to. The rows go from the bottom to the top, as PM wants them.
    HWND mHwnd = NULLHANDLE;
    QImage mImage;
    bool mShown = true; // the picture in mImage has been swapped

    // Pictures of other windows that were finished, but not swapped before the context went to
    // the next window.
    QHash<HWND, QImage> mWaiting;

    int mWay = 0; // how the last picture came to the window: 1 by the GPU, 2 through memory
    ULONG mRefused = 0; // when the GPU could not do it (ms), 0: not refused
};

// Mesa needs no window to draw into framebuffer objects.
class QOS2OffscreenSurface : public QPlatformOffscreenSurface
{
public:
    explicit QOS2OffscreenSurface(QOffscreenSurface *surface);

    QSurfaceFormat format() const override { return mFormat; }
    bool isValid() const override { return true; }

private:
    QSurfaceFormat mFormat;
};

QT_END_NAMESPACE

#endif // QT_NO_OPENGL

#endif // QOS2GLCONTEXT_H
